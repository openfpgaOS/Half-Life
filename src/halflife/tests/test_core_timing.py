import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools'))
from build_fragment_core import export_experiment, timing_metrics


class CoreTimingTests(unittest.TestCase):
    def test_fmax_uses_worst_corner_and_restriction(self):
        report = '''; Slow 1100mV 85C Model Fmax Summary ;
; 94.00 MHz ; 93.00 MHz ; ic|mp_ram|pll|general[0]|divclk ; ;
; 20.00 MHz ; 20.00 MHz ; ic|video|general[0]|divclk ; ;
; Slow 1100mV 0C Model Fmax Summary ;
; 92.00 MHz ; 91.00 MHz ; ic|mp_ram|pll|general[0]|divclk ; ;
'''
        metrics = timing_metrics(report, '')
        self.assertEqual(metrics['cpu_gpu_fmax_mhz'], 91.0)
        self.assertEqual(len(metrics['cpu_gpu_fmax_by_corner']), 2)

    def test_setup_and_hold_failures_remain_visible(self):
        summary = '''Type  : Slow 1100mV 85C Model Setup 'cpu'
Slack : -0.750
TNS   : -10.000

Type  : Fast 1100mV 0C Model Hold 'dram_clk_pin'
Slack : -0.020
TNS   : -0.040

Type  : Slow 1100mV 85C Model Hold 'cpu'
Slack : 0.300
TNS   : 0.000
'''
        metrics = timing_metrics('', summary)
        self.assertIsNone(metrics['cpu_gpu_fmax_mhz'])
        self.assertEqual(metrics['worst_hold_slack_ns'], -0.020)
        self.assertEqual(len(metrics['failing_timing_checks']), 2)

    def test_missing_reports_do_not_claim_fmax(self):
        metrics = timing_metrics('', '')
        self.assertIsNone(metrics['cpu_gpu_fmax_mhz'])
        self.assertIsNone(metrics['worst_hold_slack_ns'])

    def test_experiment_keeps_failed_qualification(self):
        with tempfile.TemporaryDirectory() as name:
            project = Path(name)
            (project / 'reports').mkdir()
            (project / 'reports/ap_core.rbf').write_bytes(bytes([1, 128, 0x35]))
            (project / 'source-receipt.json').write_text(json.dumps({'quartus_output_dir':'reports'}))
            result = dict(passed=False, fit_summary='Fitter Status : Successful',
                          assembly_met=True, memory_init_met=True, cpu_gpu_clock_mhz=100,
                          cpu_gpu_fmax_mhz=91.0, limitations=[])
            original = json.dumps(result)
            (project / 'qualification.json').write_text(original)
            artifact = export_experiment(project, result, 90)
            self.assertEqual(artifact.read_bytes(), bytes([128, 1, 0xac]))
            self.assertFalse((project / 'os30.rbf_r').exists())
            self.assertEqual((project / 'qualification.json').read_text(), original)
            receipt = json.loads((project / 'experimental.json').read_text())
            self.assertFalse(receipt['passed'])
            self.assertTrue(receipt['same_clock_fmax_target_met'])
            self.assertTrue(receipt['experimental'])

    def test_incomplete_assembly_or_missing_mif_cannot_export(self):
        for key in ('assembly_met', 'memory_init_met'):
            with self.subTest(key=key), tempfile.TemporaryDirectory() as name:
                result = dict(fit_summary='Fitter Status : Successful',
                              assembly_met=True, memory_init_met=True)
                result[key] = False
                with self.assertRaises(ValueError):
                    export_experiment(Path(name), result, 90)


if __name__ == '__main__':
    unittest.main()
