`default_nettype none


// 右回転 (5段)
//      result の bit i = data の bit (i + permute_num) mod (DIM + 1)
//      回転量の各ビットを5段に振り分ける (1段につき、決まった量の回転を0個以上)
//      次元数 (DIM + 1) は2のべき乗であること
//      回転量は命令の下位10bitなので、1024次元を超える場合も回転量は1023まで
//
//      DATE版からの変更
//          - 次元数を固定の書き下しから generate 文に置き換えた
//          - 4 + 128 の回転が 130 になっていたのを直した (2段目)
//          - 32 だけの回転が無視されていたのを直した (4段目)
module permute
    #(

         // ハイパーベクトルの次元数 - 1
         parameter DIM = 1023

     )
     (

         // in
         input wire                     clk,
         input wire                     exec,
         input wire [ DIM:0 ]           data,
         input wire [ 9:0 ]             permute_num,


         // out
         output wire [ DIM:0 ]          result

     );


    // 段数 (スレッド数と同じ)
    localparam STAGES = 5;

    // 回転量のうち使うビット数
    localparam LOG = ( $clog2( DIM + 1 ) < 10 ) ? $clog2( DIM + 1 ) : 10;


    // 回転量のビットbを受け持つ段
    //      1024次元では DATE版と同じ割り当て (0段目: 1と512、1段目: 2と256、2段目: 4と128、3段目: 8と64、4段目: 16と32)
    function automatic integer stage_of( input integer b );
        begin
            stage_of = ( b < STAGES ) ? b : ( ( LOG - 1 - b ) % STAGES );
        end
    endfunction


    /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////


    // 段ごとの回転量 (0段目は入力そのまま)
    reg [ 9:0 ]         num [ 1:STAGES-1 ];

    // 段ごとのデータ
    reg [ DIM:0 ]       stage [ 0:STAGES-1 ];


    generate

        genvar      s;
        genvar      b;

        for ( s = 0; s < STAGES; s = s + 1 ) begin : g_stage

            // この段の回転量と入力
            wire [ 9:0 ]        n;
            wire [ DIM:0 ]      in;

            if ( s == 0 ) begin : g_in

                assign n = permute_num;
                assign in = data;

            end

            else begin : g_in

                assign n = num[ s ];
                assign in = stage[ s - 1 ];

                always_ff @( posedge clk ) begin

                              if ( exec ) begin

                                  num[ s ] <= g_stage[ s - 1 ].n;

                              end

                          end

            end

            // 回転量のビットごとに、この段が受け持つ分だけ回転する
            for ( b = 0; b < LOG; b = b + 1 ) begin : g_bit

                wire [ DIM:0 ]      i;
                wire [ DIM:0 ]      o;

                if ( b == 0 ) begin : g_i

                    assign i = in;

                end

                else begin : g_i

                    assign i = g_bit[ b - 1 ].o;

                end

                if ( stage_of( b ) == s ) begin : g_o

                    // 2^b ビットの右回転
                    assign o = n[ b ] ? { i[ ( 1 << b ) - 1:0 ], i[ DIM:( 1 << b ) ] } : i;

                end

                else begin : g_o

                    assign o = i;

                end

            end

            always_ff @( posedge clk ) begin

                          if ( exec ) begin

                              stage[ s ] <= g_bit[ LOG - 1 ].o;

                          end

                      end

        end

    endgenerate


    assign result = stage[ STAGES - 1 ];


    // 次元数の確認
    //      2のべき乗でなければ、存在しないモジュールを呼んで、合成とシミュレーションをエラーで止める
    generate

        if ( ( DIM + 1 ) != ( 1 << $clog2( DIM + 1 ) ) ) begin : g_check

            DIM_plus_1_must_be_a_power_of_two check ();

        end

    endgenerate


endmodule


`default_nettype wire
