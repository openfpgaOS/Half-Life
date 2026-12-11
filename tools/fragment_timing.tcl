# Run from a fitted project: quartus_sta -t /path/to/fragment_timing.tcl
project_open ap_core
create_timing_netlist
read_sdc
update_timing_netlist
report_timing -setup -npaths 12 -detail full_path -file fragment-setup.rpt
report_timing -setup -npaths 300 -detail summary -file fragment-critical.rpt
report_timing -hold -npaths 4 -detail full_path -file fragment-hold.rpt
report_clock_fmax_summary -file fragment-fmax.rpt
foreach {tag pattern} {
    blend_product {*|cb_s*}
    blend_normalize {*|hlp_finished_color*}
    color_commit {*|fb_acc_data*}
    fog_factor {*|hlp_p2c_factor*}
    fog_products {*|hlp_p2d_*}
    fog_color {*|p2e_color*}
    alpha_product {*|hlp_p2d_alpha_product*}
    alpha_normalize {*|hlp_p2e_alpha*}
    biased_depth {*|hlp_bias_s1*}
} {
    report_timing -setup -npaths 2 -to [get_registers $pattern] -detail full_path -file fragment-$tag.rpt
}
foreach_in_collection corner [get_available_operating_conditions] {
    set model [get_operating_conditions_info $corner -model]
    set temperature [get_operating_conditions_info $corner -temperature]
    if {[string equal -nocase $model slow] && $temperature == 0} {
        set_operating_conditions $corner
        update_timing_netlist
        report_timing -setup -npaths 12 -detail full_path -file fragment-cold-setup.rpt
        report_timing -setup -npaths 300 -detail summary -file fragment-cold-critical.rpt
    }
}
delete_timing_netlist
project_close
