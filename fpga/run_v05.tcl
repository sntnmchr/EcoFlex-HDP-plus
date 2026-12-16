# EcoFlex-HDP RTL v0.5 on the XC7Z020 (PYNQ-Z1): synthesis, implementation and bitstreams
#
# Usage (Vivado Tcl Console):
#   source <path of this repository>/fpga/run_v05.tcl
#
# RTL v0.5 = v0.4 + result stream (EMIT), keep bit, counter width parameter CW.
# Jobs (EcoFlex-HDP system: Zynq PS + AXI DMA + HPU, RTL in ../src):
#   v05_cw16_m1024  16-bit bound counters, 1024-entry item memory, bitstream
#   v05_cw26_m1024  26-bit bound counters, 1024-entry item memory, bitstream
#   v05_cw26_m512   26-bit bound counters,  512-entry item memory, bitstream
#   v05_cw12_m1024  12-bit bound counters, 1024-entry item memory, no bitstream
#   v05_d512_cw16_m1024, v05_d256_cw16_m1024
#                   512-bit and 256-bit vectors, 16-bit bound counters, bitstream
#
# A job that has finished is skipped when the script is run again, so the script
# can be stopped and started again. A job that fails does not stop the others.
#
# Everything is written next to the folder of this repository, in ecoflex_v05_run.
# The one file to send back is ecoflex_v05_run/result/v05_results.txt.
# The Vivado window does not respond while the script runs.

# ---- settings -------------------------------------------------------------------
set here      [file dirname [file normalize [info script]]]
set repo      [file dirname $here]
set src_hpu   $repo/src
set work_dir  [file dirname $repo]/ecoflex_v05_run
set out_dir   $work_dir/result
set part      xc7z020clg400-1
set fclk_mhz  125
# ---------------------------------------------------------------------------------

# ---- small helpers ----------------------------------------------------------------
proc log {msg} {
    global out_dir
    set line "[clock format [clock seconds] -format {%Y-%m-%d %H:%M:%S}]  $msg"
    puts $line
    set fp [open $out_dir/run_log.txt a]
    puts $fp $line
    close $fp
}

proc read_text {file} {
    set fp [open $file r]
    set txt [read $fp]
    close $fp
    return $txt
}

proc write_text {file txt} {
    set fp [open $file w]
    puts -nonewline $fp $txt
    close $fp
}

# replaces exactly one match of a regular expression in a file
proc patch_once {file pattern replacement} {
    set txt [read_text $file]
    set n [regsub -all -- $pattern $txt $replacement new]
    if {$n != 1} { error "patch of $file: '$pattern' matched $n times (expected 1)" }
    write_text $file $new
}

# one text file with the results of all jobs (rewritten after every job)
proc collect_results {} {
    global out_dir
    set fp [open $out_dir/v05_results.txt w]
    puts $fp "#### EcoFlex-HDP RTL v0.5 batch, collected [clock format [clock seconds] -format {%Y-%m-%d %H:%M:%S}]"
    if {[catch {puts $fp "#### vivado [version -short]"}]} { puts $fp "#### vivado version not available" }
    if {[file exists $out_dir/run_log.txt]} {
        puts $fp "#### file=run_log.txt"
        puts $fp [read_text $out_dir/run_log.txt]
    }
    foreach d [lsort [glob -nocomplain -types d -directory $out_dir *]] {
        foreach {f maxlines} {summary.txt 0 error.txt 60 utilization_hier.txt 0 utilization_hier_synth.txt 0
                              timing_short.txt 400 power.txt 70 failing_groups.txt 60} {
            if {![file exists $d/$f]} { continue }
            puts $fp "#### job=[file tail $d] file=$f"
            set lines [split [read_text $d/$f] "\n"]
            if {$maxlines > 0 && [llength $lines] > $maxlines} { set lines [lrange $lines 0 [expr {$maxlines - 1}]] }
            puts $fp [join $lines "\n"]
        }
    }
    close $fp
}

proc run_job {name script} {
    global out_dir
    set od $out_dir/$name
    if {[file exists $od/done.txt]} {
        log "$name: finished in an earlier run, skipped"
        return
    }
    file mkdir $od
    file delete -force $od/error.txt
    log "$name: start"
    set t0 [clock seconds]
    set rc [catch {uplevel #0 $script} msg]
    set einfo ""
    if {$rc && [info exists ::errorInfo]} { set einfo $::errorInfo }
    set min [format %.1f [expr {([clock seconds] - $t0) / 60.0}]]
    if {$rc} {
        log "$name: FAILED after $min min: [lindex [split $msg "\n"] 0]"
        write_text $od/error.txt "$msg\n\n$einfo\n"
    } else {
        write_text $od/done.txt "finished in $min min\n"
        log "$name: finished in $min min"
    }
    catch {close_design -quiet}
    catch {close_project -quiet}
    if {[catch {collect_results} msg]} { puts "WARNING: v05_results.txt not written: $msg" }
}

proc worst_slack {type} {
    set tp [get_timing_paths -$type -max_paths 1 -nworst 1]
    if {[llength $tp] == 0} { error "no constrained $type timing path" }
    return [get_property SLACK [lindex $tp 0]]
}

proc write_reports {dir depth} {
    file mkdir $dir
    foreach cmd [list \
        [list report_utilization -file $dir/utilization.txt] \
        [list report_utilization -hierarchical -hierarchical_depth $depth -file $dir/utilization_hier.txt] \
        [list report_timing_summary -max_paths 5 -file $dir/timing_summary.txt] \
        [list report_timing -setup -max_paths 3 -nworst 1 -file $dir/timing_short.txt] \
        [list report_power -file $dir/power.txt] ] {
        if {[catch {eval $cmd} msg]} { puts "WARNING: [lindex $cmd 0] failed: $msg" }
    }
}

# ---- EcoFlex-HDP system: project, block design, implementation ------------------------
proc make_bd {bd_name fclk_mhz} {
    create_bd_design $bd_name

    # Zynq PS with the PYNQ-Z1 preset (DDR, 50 MHz PS clock, MIO)
    create_bd_cell -type ip -vlnv xilinx.com:ip:processing_system7 ps7
    apply_bd_automation -rule xilinx.com:bd_rule:processing_system7 \
        -config {make_external "FIXED_IO, DDR" apply_board_preset "1" Master "Disable" Slave "Disable"} \
        [get_bd_cells ps7]
    set_property -dict [list \
        CONFIG.PCW_FPGA0_PERIPHERAL_FREQMHZ $fclk_mhz \
        CONFIG.PCW_USE_M_AXI_GP0 {1} \
        CONFIG.PCW_USE_S_AXI_HP0 {1} \
        CONFIG.PCW_USE_FABRIC_INTERRUPT {0} ] [get_bd_cells ps7]

    # AXI DMA: direct register mode, 32-bit streams, 26-bit length register
    create_bd_cell -type ip -vlnv xilinx.com:ip:axi_dma axi_dma_0
    set_property -dict [list \
        CONFIG.c_include_sg {0} \
        CONFIG.c_sg_include_stscntrl_strm {0} \
        CONFIG.c_sg_length_width {26} \
        CONFIG.c_include_mm2s {1} \
        CONFIG.c_include_s2mm {1} \
        CONFIG.c_m_axi_mm2s_data_width {32} \
        CONFIG.c_m_axis_mm2s_tdata_width {32} \
        CONFIG.c_m_axi_s2mm_data_width {32} \
        CONFIG.c_mm2s_burst_size {256} \
        CONFIG.c_s2mm_burst_size {16} ] [get_bd_cells axi_dma_0]

    # HPU (RTL module reference)
    create_bd_cell -type module -reference top hpu_0

    connect_bd_intf_net [get_bd_intf_pins axi_dma_0/M_AXIS_MM2S] [get_bd_intf_pins hpu_0/S_AXIS]
    connect_bd_intf_net [get_bd_intf_pins hpu_0/M_AXIS]          [get_bd_intf_pins axi_dma_0/S_AXIS_S2MM]

    apply_bd_automation -rule xilinx.com:bd_rule:axi4 \
        -config {Clk_master {Auto} Clk_slave {Auto} Clk_xbar {Auto} Master {/ps7/M_AXI_GP0} Slave {/axi_dma_0/S_AXI_LITE} ddr_seg {Auto} intc_ip {New AXI Interconnect} master_apm {0}} \
        [get_bd_intf_pins axi_dma_0/S_AXI_LITE]
    apply_bd_automation -rule xilinx.com:bd_rule:axi4 \
        -config {Clk_master {Auto} Clk_slave {Auto} Clk_xbar {Auto} Master {/ps7/M_AXI_GP0} Slave {/hpu_0/S_AXI} ddr_seg {Auto} intc_ip {New AXI Interconnect} master_apm {0}} \
        [get_bd_intf_pins hpu_0/S_AXI]
    apply_bd_automation -rule xilinx.com:bd_rule:axi4 \
        -config {Clk_master {Auto} Clk_slave {Auto} Clk_xbar {Auto} Master {/axi_dma_0/M_AXI_MM2S} Slave {/ps7/S_AXI_HP0} ddr_seg {Auto} intc_ip {Auto} master_apm {0}} \
        [get_bd_intf_pins ps7/S_AXI_HP0]
    apply_bd_automation -rule xilinx.com:bd_rule:axi4 \
        -config {Clk_master {Auto} Clk_slave {Auto} Clk_xbar {Auto} Master {/axi_dma_0/M_AXI_S2MM} Slave {/ps7/S_AXI_HP0} ddr_seg {Auto} intc_ip {Auto} master_apm {0}} \
        [get_bd_intf_pins axi_dma_0/M_AXI_S2MM]

    set rst_cell [lindex [get_bd_cells -filter {VLNV =~ "*:proc_sys_reset:*"}] 0]
    foreach {pin src} [list hpu_0/AXIS_ACLK ps7/FCLK_CLK0 hpu_0/AXIS_ARESETN $rst_cell/peripheral_aresetn \
                            hpu_0/S_AXI_ACLK ps7/FCLK_CLK0 hpu_0/S_AXI_ARESETN $rst_cell/peripheral_aresetn] {
        if {[llength [get_bd_nets -quiet -of_objects [get_bd_pins $pin]]] == 0} {
            connect_bd_net [get_bd_pins $src] [get_bd_pins $pin]
        }
    }

    assign_bd_address
    regenerate_bd_layout
    if {[catch {validate_bd_design} msg]} { puts "WARNING: validate_bd_design reported: $msg" }
    save_bd_design

    set amap ""
    foreach seg [get_bd_addr_segs -of_objects [get_bd_addr_spaces ps7/Data]] {
        append amap [format "address  %-36s offset=%s range=%s\n" [get_property NAME $seg] \
            [get_property OFFSET $seg] [get_property RANGE $seg]]
    }
    return $amap
}

proc run_wns {r} {
    set w [get_property STATS.WNS [get_runs $r]]
    if {$w eq ""} { return -999 }
    return $w
}

proc write_failing_groups {file} {
    set paths [get_timing_paths -setup -max_paths 20000 -nworst 1 -slack_lesser_than 0]
    array set cnt {}
    array set worst {}
    array set lv {}
    foreach p $paths {
        set key ""
        foreach prop {STARTPOINT_PIN ENDPOINT_PIN} {
            set x [get_property $prop $p]
            regsub -all {\[[0-9]+\]} $x {[*]} x
            regsub -all {_reg_[0-9_]+} $x {_reg_*} x
            regsub -all {_rep(__[0-9]+)?} $x {} x
            append key $x "  "
        }
        set sl [get_property SLACK $p]
        if {![info exists cnt($key)]} { set cnt($key) 0; set worst($key) $sl; set lv($key) [get_property LOGIC_LEVELS $p] }
        incr cnt($key)
        if {$sl < $worst($key)} { set worst($key) $sl; set lv($key) [get_property LOGIC_LEVELS $p] }
    }
    set rows {}
    foreach key [array names cnt] { lappend rows [list $worst($key) $cnt($key) $lv($key) $key] }
    set rows [lsort -real -index 0 $rows]
    set fp [open $file w]
    puts $fp "failing endpoints listed: [llength $paths]"
    puts $fp "worst_slack  count  logic_levels  startpoint  endpoint"
    foreach r [lrange $rows 0 399] { puts $fp [join $r "  "] }
    close $fp
}

# dim: highest bit index of a hypervector (1023, 511, 255); iaw: item memory address width
# cw: width of the bound counters
# bitstream: 1 = also write the bitstream and try a second strategy if timing fails
proc hpu_job {name dim iaw cw bitstream} {
    global src_hpu work_dir out_dir part fclk_mhz
    set od $out_dir/$name
    set jd $work_dir/$name
    set bd_name design_1
    file mkdir $jd

    # a fresh copy of the RTL with the three parameters of top.v set for this job
    file delete -force $jd/rtl
    file copy $src_hpu $jd/rtl
    patch_once $jd/rtl/top.v {parameter\s+DIM\s*=\s*1023\s*;} "parameter DIM = $dim;"
    patch_once $jd/rtl/top.v {parameter\s+IAW\s*=\s*9\s*;}    "parameter IAW = $iaw;"
    patch_once $jd/rtl/top.v {parameter\s+CW\s*=\s*26\s*;}    "parameter CW = $cw;"

    create_project -force p $jd/p -part $part
    set bp [lindex [get_board_parts -quiet *pynq-z1*] 0]
    if {$bp eq ""} { error "PYNQ-Z1 board files not found (get_board_parts *pynq-z1* returned nothing)" }
    set_property board_part $bp [current_project]

    set rtl {}
    foreach f {top.v main/seq.sv main/get_enable.sv main/stream_ctrl.sv main/buffer_ctrl.sv main/core.sv
               main/central_core.sv kit/counter.sv kit/selector.sv kit/agu.sv kit/permute.sv} {
        if {![file exists $jd/rtl/$f]} { error "missing source: $jd/rtl/$f" }
        lappend rtl $jd/rtl/$f
    }
    add_files -norecurse $rtl
    update_compile_order -fileset sources_1

    set amap [make_bd $bd_name $fclk_mhz]
    set wrapper [make_wrapper -files [get_files $bd_name.bd] -top]
    add_files -norecurse $wrapper
    set_property top ${bd_name}_wrapper [current_fileset]
    update_compile_order -fileset sources_1

    set head ""
    append head "job      $name\n"
    append head "design   EcoFlex-HDP system (Zynq PS, AXI DMA, HPU RTL v0.5), $part, $fclk_mhz MHz\n"
    append head "DIM      [expr {$dim + 1}] bits (parameter DIM=$dim)\n"
    append head "item     [expr {1 << $iaw}] entries per HD core (parameter IAW=$iaw)\n"
    append head "counter  $cw bits (parameter CW=$cw)\n"
    append head $amap
    write_text $od/summary.txt "${head}status   project made; runs not finished\n"

    set_property strategy Performance_ExplorePostRoutePhysOpt [get_runs impl_1]
    if {$bitstream} {
        launch_runs impl_1 -to_step write_bitstream -jobs 4
    } else {
        launch_runs impl_1 -jobs 4
    }
    wait_on_run impl_1
    if {[get_property PROGRESS [get_runs impl_1]] ne "100%"} {
        error "impl_1 did not finish: synth_1 [get_property STATUS [get_runs synth_1]]; impl_1 [get_property STATUS [get_runs impl_1]]"
    }
    set best impl_1
    if {$bitstream && [run_wns impl_1] < 0} {
        puts "==== $name: timing not met; running impl_2 (Performance_ExtraTimingOpt) ===="
        if {[catch {
            create_run impl_2 -parent_run synth_1 -flow [get_property FLOW [get_runs impl_1]] \
                -strategy Performance_ExtraTimingOpt
            launch_runs impl_2 -to_step write_bitstream -jobs 4
            wait_on_run impl_2
        } msg]} {
            puts "WARNING: impl_2 could not be run: $msg"
        } elseif {[get_property PROGRESS [get_runs impl_2]] eq "100%" && [run_wns impl_2] > [run_wns impl_1]} {
            set best impl_2
        }
    }

    set body "used     $best\n"
    foreach r [get_runs impl_*] {
        append body "run      $r  strategy [get_property STRATEGY $r]\n"
        append body "  status   [get_property STATUS $r]\n"
        append body "  WNS      [get_property STATS.WNS $r]\n"
        append body "  TNS      [get_property STATS.TNS $r]\n"
        append body "  WHS      [get_property STATS.WHS $r]\n"
        append body "  THS      [get_property STATS.THS $r]\n"
    }
    write_text $od/summary.txt "${head}${body}"

    open_run $best
    write_reports $od 4
    foreach {label pat} {seq */hpu_0/inst/seq/* input_register */hpu_0/inst/inst_*_reg* counter_reset */hpu_0/inst/cnt_rst_reg*} {
        if {[catch {
            set cells [get_cells -hierarchical -filter "NAME =~ $pat && IS_SEQUENTIAL"]
            set tp [get_timing_paths -setup -from $cells -max_paths 1]
            append body "worst slack from $label: [get_property SLACK $tp]  (levels [get_property LOGIC_LEVELS $tp], to [get_property ENDPOINT_PIN $tp])\n"
        } msg]} { append body "worst slack from $label: not available ($msg)\n" }
    }
    if {[run_wns $best] < 0} {
        if {[catch {write_failing_groups $od/failing_groups.txt} msg]} { append body "failing_groups.txt not written: $msg\n" }
    }
    if {$bitstream} {
        if {[catch {
            file copy -force $jd/p/p.runs/$best/${bd_name}_wrapper.bit $od/ecoflex_$name.bit
            file copy -force $jd/p/p.gen/sources_1/bd/$bd_name/hw_handoff/$bd_name.hwh $od/ecoflex_$name.hwh
        } msg]} { append body "bitstream files not copied: $msg\n" } else { append body "bitstream ecoflex_$name.bit and ecoflex_$name.hwh are in this folder\n" }
    }
    write_text $od/summary.txt "${head}${body}"
}

# ---- jobs ---------------------------------------------------------------------------
file mkdir $out_dir
log "==== batch start: package $here, work folder $work_dir ===="
if {![file isdirectory $src_hpu]} { error "folder not found: $src_hpu" }

# a project that is open in this Vivado session is closed first
if {![catch {current_project}]} { catch {close_design}; close_project }

#        name                        job                  DIM IAW CW bitstream
run_job v05_cw16_m1024 { hpu_job v05_cw16_m1024 1023 10 16 1 }
run_job v05_cw26_m1024 { hpu_job v05_cw26_m1024 1023 10 26 1 }
run_job v05_cw26_m512  { hpu_job v05_cw26_m512  1023  9 26 1 }
run_job v05_cw12_m1024 { hpu_job v05_cw12_m1024 1023 10 12 0 }
run_job v05_d512_cw16_m1024 { hpu_job v05_d512_cw16_m1024 511 10 16 1 }
run_job v05_d256_cw16_m1024 { hpu_job v05_d256_cw16_m1024 255 10 16 1 }

collect_results
log "==== batch end. Send this file: $out_dir/v05_results.txt ===="
