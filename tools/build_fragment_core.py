#!/usr/bin/env python3
"""Build/qualify the isolated Half-Life GPU through its Makefile.

Only a fit with nonnegative timing slack is published as os30.rbf_r. A failed
attempt retains its reports and source receipt. An explicitly requested
experimental build can export a separately named, unqualified bitstream.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess

from fragment_core import ROOT


def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()


def timing_metrics(report, summary):
    """Keep same-clock Fmax distinct from complete timing sign-off at the PLL rate."""
    fmax = []
    corner = None
    for line in report.splitlines():
        title = re.match(r"; (.+ Model) Fmax Summary\s*;", line)
        if title:
            corner = title[1]
        fields = [part.strip() for part in line.split(';')]
        if len(fields) >= 5 and 'mp_ram|' in fields[3] and 'general[0]' in fields[3]:
            value = re.fullmatch(r"([0-9.]+) MHz", fields[2])
            if value and corner:
                fmax.append({'corner':corner, 'restricted_fmax_mhz':float(value[1])})
    checks = [{'type':kind, 'slack_ns':float(slack)} for kind, slack in re.findall(
        r"^Type\s*:\s*(.+)\nSlack\s*:\s*([-+0-9.]+)", summary, re.M)]
    holds = [check['slack_ns'] for check in checks if ' Model Hold ' in check['type']]
    return {'cpu_gpu_fmax_by_corner':fmax,
            'cpu_gpu_fmax_mhz':min((item['restricted_fmax_mhz'] for item in fmax), default=None),
            'worst_hold_slack_ns':min(holds, default=None),
            'failing_timing_checks':[check for check in checks if check['slack_ns'] < 0]}


def qualify(project):
    target=project/"src/fpga/targets/pocket"
    inputs=json.loads((project/"source-receipt.json").read_text())
    for name,digest in inputs["source_sha256"].items():
        if sha(project/name)!=digest:raise ValueError("staged input changed: "+name)
    reports=project/inputs.get("quartus_output_dir", "src/fpga/targets/pocket/output_files")
    fit=(reports/"ap_core.fit.summary").read_text()
    # Quartus reports may contain Latin-1 degree symbols in clock/PLL sections.
    fit_report=(reports/"ap_core.fit.rpt").read_text(encoding="latin-1")
    seed=re.search(r"; Fitter Initial Placement Seed\s*;\s*(\d+)\s*;",fit_report)
    version=re.search(r"^Quartus Prime Version (.+)$",fit_report,re.M)
    timing=(reports/"ap_core.sta.summary").read_text()
    slacks=[float(v) for v in re.findall(r"^Slack\s*:\s*([-+0-9.]+)",timing,re.M)]
    result={"passed":False,"physical_pocket_verified":False,
        "cpu_gpu_clock_mhz":inputs.get("cpu_gpu_clock_mhz",100),
        "fitter_seed":int(seed.group(1)) if seed else None,
        "quartus_version":version.group(1) if version else None,
        "source_receipt_sha256":sha(project/"source-receipt.json"),
        "worst_slack_ns":min(slacks) if slacks else None,
        "fit_summary":fit,"timing_summary":timing,
        "timing_met":bool(slacks) and min(slacks)>=0,
        "limitations":["Quartus fit and static timing only; physical Pocket and external-memory operation need device testing",
            "Pixel/command RTL tests are a separate required check"]}
    result.update(timing_metrics((reports/"ap_core.sta.rpt").read_text(encoding="latin-1"), timing))
    for name in ("fit","sta","map","asm"):
        p=reports/f"ap_core.{name}.rpt"
        if p.exists():result[name+"_report_sha256"]=sha(p)
    raw=reports/"ap_core.rbf"
    asm=reports/"ap_core.asm.rpt"
    # The bitstream must postdate the fit and the pre-build snapshot of its
    # inputs (prepare_core_make.py --snapshot keeps ap_core.qsf.host; the
    # receipt itself is updated after the build by --compiled).
    job=inputs.get("profile",{}).get("job")
    host=target/"bld"/str(job)/"ap_core.qsf.host"
    snapshot_time=(host if host.exists() else project/"source-receipt.json").stat().st_mtime
    result["assembly_met"]=bool(asm.exists() and
        re.search(r"; Assembler Status\s*; Successful",asm.read_text()) and raw.exists() and
        raw.stat().st_mtime >= max((reports/"ap_core.fit.summary").stat().st_mtime, snapshot_time))
    result["memory_init_met"] = not any(re.search(r'Warning \(127003\)|can.t find.*\.mif',
        (reports/f"ap_core.{name}.rpt").read_text(encoding="latin-1"), re.I)
        for name in ("map", "fit", "asm"))
    if "Fitter Status : Successful" in fit and result["timing_met"] and result["assembly_met"] and result["memory_init_met"]:
        # Pocket configuration consumes bits least-significant-first.
        reverse=bytes(int(f"{v:08b}"[::-1],2) for v in range(256))
        artifact=project/"os30.rbf_r"
        artifact.write_bytes(raw.read_bytes().translate(reverse))
        result.update(passed=True,bitstream_sha256=sha(artifact),raw_rbf_sha256=sha(raw))
    (project/"qualification.json").write_text(json.dumps(result,indent=2)+"\n")
    return result


def export_experiment(project, result, target_mhz):
    """Export the requested overclock without changing qualification.passed."""
    if not ("Fitter Status : Successful" in result['fit_summary'] and
            result['assembly_met'] and result['memory_init_met']):
        raise ValueError('Experimental export still requires a complete fit, assembly and memory initialization')
    inputs=json.loads((project/'source-receipt.json').read_text())
    reports=project/inputs.get('quartus_output_dir', 'src/fpga/targets/pocket/output_files')
    raw=reports/'ap_core.rbf'
    artifact=project/f"os30-experimental-{result['cpu_gpu_clock_mhz']}mhz.rbf_r"
    reverse=bytes(int(f'{v:08b}'[::-1],2) for v in range(256))
    artifact.write_bytes(raw.read_bytes().translate(reverse))
    receipt=dict(result, experimental=True, artifact=artifact.name,
                 bitstream_sha256=sha(artifact), raw_rbf_sha256=sha(raw),
                 timing_target_mhz=target_mhz,
                 same_clock_fmax_target_met=(result['cpu_gpu_fmax_mhz'] is not None and
                                             result['cpu_gpu_fmax_mhz'] >= target_mhz),
                 qualification_sha256=sha(project/'qualification.json'))
    receipt['limitations']=result['limitations']+[
        f"Same-clock Fmax does not qualify a {result['cpu_gpu_clock_mhz']} MHz clock with failing timing checks",
        'Experimental artifact; not published into the qualified SDK or release package']
    (project/'experimental.json').write_text(json.dumps(receipt,indent=2)+'\n')
    return artifact


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out",type=Path,default=ROOT/"build/halflife-core")
    parser.add_argument("--qualify-only",action="store_true")
    parser.add_argument("--native",action="store_true",help="use installed Quartus through Make")
    parser.add_argument("--no-blend-registers",action="store_true",help="drop the timing-only blend product registers")
    parser.add_argument("--clock-mhz",type=int,choices=(90,95,100),default=95)
    parser.add_argument("--experimental",action="store_true",help="export a separately named build even if setup timing fails")
    parser.add_argument("--timing-target-mhz",type=float,default=90)
    args=parser.parse_args();project=args.out.resolve()
    if not args.qualify_only:
        # The pinned core and profile come from src/halflife/vendor/core-pin.json; the
        # Makefile stages, fits and qualifies. Firmware is never rebuilt.
        command=["make", "-C", str(ROOT/"src/halflife/fpga"), "experimental" if args.experimental else "all",
                 f"CORE_BUILD={project}", f"TIMING_TARGET_MHZ={args.timing_target_mhz}",
                 f"BLEND_REGISTERS={0 if args.no_blend_registers else 1}", f"CLOCK_MHZ={args.clock_mhz}"]
        if args.native:
            command += ["USE_QUARTUS_CONTAINER=0"]
        subprocess.run(command,check=True)
        return
    result=qualify(project)
    print(json.dumps({k:result[k] for k in ("passed","timing_met","worst_slack_ns","cpu_gpu_fmax_mhz","worst_hold_slack_ns")},indent=2))
    if args.experimental:
        print(export_experiment(project, result, args.timing_target_mhz))
        return
    if not result["passed"]:raise SystemExit("No deployable bitstream published: inspect qualification.json")


if __name__=="__main__":main()
