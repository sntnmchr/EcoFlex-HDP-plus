`default_nettype none


// シーケンサ (仕様 v0.3)
//      プログラム (最大32語) と入力データのバイト列から、HDコア向けの16bit命令を作る
//      HDコアは変更しない
//
//      [31:29] 種類
//      STEP   [28] E  [27:23] op  [22:21] sel  [20:17] woff  [9:0] imm
//      LOOP   [28:8] 回数 (1以上)  [7:4] adv  [3:0] cadd
//      ENDL
//      ADV    [21:10] バイト数  [9:0] 加算値
//      CNTSET [9:0]
//      MASK   [9:0]
//      LAST   [0] 結果を送ったあとカウンタを消し、送り終わるまで待つ (EMIT)
//             [1] いちばん内側のくり返しの最後の回 (くり返しの外も含む) だけTLASTを付ける ([0]が1のとき)
//             [1:0] = 0 は従来のlast (待たない、カウンタは消さない、TLASTを付ける)
//      HALT
//
//      v0.5 (結果を続けて送る)
//          - LASTに[1:0]を足した。HDコアへ出す命令は従来と同じ0x0100
//
//      v0.2からの変更 (出力する命令の並びは同じ)
//          - 125MHzで動くように、制御と命令の組み立てを2段に分けた
//          - データバッファを64バイトにした
//          - データを使うSTEPは、32バイト以上たまるか、転送の最後 (TLAST) を受け取るまで待つ
module seq
    (

        // in
        input wire                  clk,
        // シーケンサを使わない間は1
        input wire                  rst,

        // プログラムメモリ書き込み
        input wire                  wclk,
        input wire                  prog_we,
        input wire [ 4:0 ]          prog_wa,
        input wire [ 31:0 ]         prog_wd,

        // 入力データ (1語 = 4バイト、下位バイトが先)
        input wire                  s_valid,
        input wire                  s_last,
        input wire [ 31:0 ]         s_data,

        // 結果の送信とカウンタの消去が終わった (EMITの待ちを解く)
        input wire                  emit_done,


        // out
        output wire                 s_ready,
        // HDコアへ渡す命令 ({ コア1, コア0 })
        output reg                  o_valid,
        output reg [ 31:0 ]         o_data,
        output wire                 halted,
        output wire [ 4:0 ]         pc_out,
        // EMITを出してから emit_done が来るまで1
        output reg                  emit_act,
        // 送信中の結果にTLASTを付けない
        output reg                  emit_cont

    );


    localparam K_STEP   = 3'd0;
    localparam K_LOOP   = 3'd1;
    localparam K_ENDL   = 3'd2;
    localparam K_ADV    = 3'd3;
    localparam K_CNTSET = 3'd4;
    localparam K_MASK   = 3'd5;
    localparam K_LAST   = 3'd6;
    localparam K_HALT   = 3'd7;


    /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////


    // プログラムメモリ
    (* ram_style = "distributed" *)
    reg [ 31:0 ]        prog [ 0:31 ];

    always_ff @( posedge wclk ) begin

                  if ( prog_we ) begin

                      prog[ prog_wa ] <= prog_wd;

                  end

              end


    reg [ 4:0 ]         pc;
    reg                 halt_r;
    // 停止中、またはEMITの待ち (halt_r | 待ち を1個のレジスタで持つ)
    reg                 stop_r;

    wire [ 31:0 ]       u      = prog[ pc ];
    wire [ 2:0 ]        kind   = u[ 31:29 ];
    wire                u_e    = u[ 28 ];
    wire [ 4:0 ]        u_op   = u[ 27:23 ];
    wire [ 1:0 ]        u_sel  = u[ 22:21 ];
    wire [ 3:0 ]        u_woff = u[ 20:17 ];
    wire [ 9:0 ]        u_imm  = u[ 9:0 ];

    wire                is_step   = ( kind == K_STEP ) & ~stop_r;
    wire                is_endl   = ( kind == K_ENDL ) & ~stop_r;
    wire                is_adv    = ( kind == K_ADV ) & ~stop_r;
    wire                is_cntset = ( kind == K_CNTSET ) & ~stop_r;
    wire                is_last   = ( kind == K_LAST ) & ~stop_r;

    assign pc_out = pc;


    /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////


    // データバッファ (64バイトの循環バッファ、書き込みは4バイト単位)
    (* ram_style = "distributed" *)
    reg [ 31:0 ]        win [ 0:15 ];
    // 書き込み位置 (語)
    reg [ 3:0 ]         wp;
    // 先頭位置 (バイト)
    reg [ 5:0 ]         hp;
    // 先頭から先に入っているバイト数
    // 負の値は、これから届くデータのうち読み捨てる分
    reg signed [ 15:0 ] avail;
    // 転送の最後の語を受け取った
    reg                 eos;
    reg                 ready_r;

    // 停止後は残りを全部読み捨てる
    assign s_ready = halt_r | ready_r;

    wire                accept = s_valid & ready_r & ~halt_r;

    always_ff @( posedge clk ) begin

                  if ( accept ) begin

                      win[ wp ] <= s_data;

                  end

              end

    // データを使うSTEPを進めてよい
    wire                have = eos | ( ~avail[ 15 ] & ( avail[ 14:5 ] != 10'd0 ) );


    /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////


    // STEPの中の位置
    // スレッド番号 (0 - 4)
    reg [ 2:0 ]         k;
    // マスクが1の組を数えた順番
    reg [ 3:0 ]         e;

    reg [ 9:0 ]         cnt;
    reg [ 9:0 ]         mask;
    // マスクを2bitずつずらしたもの (下位2bitが今のスレッドの分)
    reg [ 9:0 ]         msh;

    wire                a0 = msh[ 0 ];
    wire                a1 = msh[ 1 ];

    wire [ 3:0 ]        e1 = e + { 3'd0, a0 };
    wire [ 3:0 ]        e2 = e1 + { 3'd0, a1 };

    wire                data_wait = is_step & ( u_sel == 2'd2 ) & ( a0 | a1 ) & ~have;
    wire                step_fire = is_step & ~data_wait;
    wire                step_done = step_fire & ( k == 3'd4 );


    // くり返し (2重まで)
    // top ... いちばん内側、nxt ... その外側
    reg [ 1:0 ]         sp;
    reg [ 4:0 ]         top_start, nxt_start;
    reg [ 20:0 ]        top_count, nxt_count;
    reg [ 3:0 ]         top_adv, nxt_adv;
    reg [ 3:0 ]         top_cadd, nxt_cadd;
    // 残り1回
    reg                 top_last, nxt_last;

    wire                loop_end = ( step_done & u_e ) | is_endl;


    // 次の値の候補を先に作っておき、最後に loop_end で選ぶ
    wire signed [ 15:0 ] inc     = accept ? 16'sd4 : 16'sd0;
    wire signed [ 15:0 ] a_keep  = avail + inc;
    wire signed [ 15:0 ] a_loop  = avail + inc - $signed( { 12'd0, top_adv } );
    wire signed [ 15:0 ] a_adv   = avail + inc - $signed( { 4'd0, u[ 21:10 ] } );

    wire [ 5:0 ]        hp_loop  = hp + { 2'd0, top_adv };
    wire [ 5:0 ]        hp_adv   = hp + u[ 15:10 ];

    wire [ 9:0 ]        cnt_loop = cnt + { 6'd0, top_cadd };
    wire [ 9:0 ]        cnt_adv  = cnt + u[ 9:0 ];


    always_ff @( posedge clk ) begin

                  if ( rst ) begin

                      pc <= 5'd0;
                      halt_r <= 1'b0;
                      stop_r <= 1'b0;
                      emit_act <= 1'b0;
                      emit_cont <= 1'b0;
                      k <= 3'd0;
                      e <= 4'd0;
                      cnt <= 10'd0;
                      mask <= 10'h3ff;
                      msh <= 10'h3ff;
                      sp <= 2'd0;
                      wp <= 4'd0;
                      hp <= 6'd0;
                      avail <= 16'sd0;
                      eos <= 1'b0;
                      ready_r <= 1'b1;

                  end

                  else begin

                      // データバッファ
                      if ( accept ) begin

                          wp <= wp + 4'd1;

                          if ( s_last ) begin

                              eos <= 1'b1;

                          end

                      end

                      // 1サイクル前の値で決める (次に4バイト増えても64を超えない)
                      ready_r <= avail[ 15 ] | ( avail[ 14:0 ] <= 15'd56 );

                      avail <= loop_end ? a_loop : is_adv ? a_adv : a_keep;
                      hp <= loop_end ? hp_loop : is_adv ? hp_adv : hp;
                      cnt <= loop_end ? cnt_loop : is_adv ? cnt_adv : is_cntset ? u[ 9:0 ] : cnt;


                      // EMITの待ちを解く (待っている間は下の stop_r の枝にいるので、ほかの代入と重ならない)
                      if ( emit_done & emit_act ) begin

                          stop_r <= halt_r;
                          emit_act <= 1'b0;
                          emit_cont <= 1'b0;

                      end


                      if ( stop_r ) begin

                          ;

                      end

                      else if ( loop_end ) begin

                          k <= 3'd0;
                          e <= 4'd0;
                          msh <= mask;

                          if ( ~top_last ) begin

                              top_count <= top_count - 21'd1;
                              top_last <= ( top_count == 21'd2 );
                              pc <= top_start;

                          end

                          else begin

                              top_start <= nxt_start;
                              top_count <= nxt_count;
                              top_adv <= nxt_adv;
                              top_cadd <= nxt_cadd;
                              top_last <= nxt_last;
                              sp <= sp - 2'd1;
                              pc <= pc + 5'd1;

                          end

                      end

                      else if ( is_step ) begin

                          if ( step_done ) begin

                              k <= 3'd0;
                              e <= 4'd0;
                              msh <= mask;
                              pc <= pc + 5'd1;

                          end

                          else if ( step_fire ) begin

                              k <= k + 3'd1;
                              e <= e2;
                              msh <= { 2'b00, msh[ 9:2 ] };

                          end

                      end

                      else begin

                          case ( kind )

                              K_LOOP: begin
                                  nxt_start <= top_start;
                                  nxt_count <= top_count;
                                  nxt_adv <= top_adv;
                                  nxt_cadd <= top_cadd;
                                  nxt_last <= top_last;
                                  top_start <= pc + 5'd1;
                                  top_count <= u[ 28:8 ];
                                  top_adv <= u[ 7:4 ];
                                  top_cadd <= u[ 3:0 ];
                                  top_last <= ( u[ 28:8 ] == 21'd1 );
                                  sp <= sp + 2'd1;
                                  pc <= pc + 5'd1;
                              end

                              K_ADV:
                                  pc <= pc + 5'd1;

                              K_CNTSET:
                                  pc <= pc + 5'd1;

                              K_MASK: begin
                                  mask <= u[ 9:0 ];
                                  msh <= u[ 9:0 ];
                                  pc <= pc + 5'd1;
                              end

                              K_LAST: begin
                                  pc <= pc + 5'd1;
                                  if ( u[ 0 ] ) begin
                                      stop_r <= 1'b1;
                                      emit_act <= 1'b1;
                                      emit_cont <= ~( u[ 1 ] & ( ( sp == 2'd0 ) | top_last ) );
                                  end
                              end

                              K_HALT: begin
                                  halt_r <= 1'b1;
                                  stop_r <= 1'b1;
                              end

                              default:
                                  ;

                          endcase

                      end

                  end

              end


    /////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////


    // 命令の組み立て 1段目 (バッファの位置と番号を決める)
    reg                 d_valid;
    reg                 d_last;
    reg [ 4:0 ]         d_op;
    reg [ 1:0 ]         d_sel;
    reg [ 9:0 ]         d_imm;
    reg                 d_a0;
    reg                 d_a1;
    reg [ 5:0 ]         d_i0;
    reg [ 5:0 ]         d_i1;
    reg [ 9:0 ]         d_c0;
    reg [ 9:0 ]         d_c1;

    always_ff @( posedge clk ) begin

                  if ( rst ) begin

                      d_valid <= 1'b0;
                      d_last <= 1'b0;

                  end

                  else begin

                      d_valid <= step_fire;
                      d_last <= is_last;

                  end

                  d_op <= u_op;
                  d_sel <= u_sel;
                  d_imm <= u_imm;
                  d_a0 <= a0;
                  d_a1 <= a1;
                  d_i0 <= hp + { 2'd0, e } + { 2'd0, u_woff };
                  d_i1 <= hp + { 2'd0, e1 } + { 2'd0, u_woff };
                  d_c0 <= cnt + { 6'd0, e };
                  d_c1 <= cnt + { 6'd0, e1 };

              end


    // 命令の組み立て 2段目 (バッファを読んで命令にする)
    // 1段目で位置を決めたバイトは、次のサイクルではまだ上書きされていない
    wire [ 31:0 ]       w0 = win[ d_i0[ 5:2 ] ];
    wire [ 31:0 ]       w1 = win[ d_i1[ 5:2 ] ];
    wire [ 7:0 ]        b0 = w0[ 8 * d_i0[ 1:0 ] +: 8 ];
    wire [ 7:0 ]        b1 = w1[ 8 * d_i1[ 1:0 ] +: 8 ];

    wire [ 9:0 ]        v0 = ( d_sel == 2'd1 ) ? d_c0 : ( d_sel == 2'd2 ) ? ( { 2'd0, b0 } + d_imm ) : d_imm;
    wire [ 9:0 ]        v1 = ( d_sel == 2'd1 ) ? d_c1 : ( d_sel == 2'd2 ) ? ( { 2'd0, b1 } + d_imm ) : d_imm;

    wire [ 15:0 ]       inst0 = d_a0 ? { d_op, 1'b0, v0 } : 16'd0;
    wire [ 15:0 ]       inst1 = d_a1 ? { d_op, 1'b0, v1 } : 16'd0;

    always_ff @( posedge clk ) begin

                  if ( rst ) begin

                      o_valid <= 1'b0;
                      o_data <= 32'd0;

                  end

                  else begin

                      o_valid <= d_valid | d_last;
                      o_data <= d_last ? 32'h0000_0100 : { inst1, inst0 };

                  end

              end


    // 最後の命令を出し終わってから停止を知らせる
    assign halted = halt_r & ~d_valid & ~d_last & ~o_valid;


endmodule


`default_nettype wire
