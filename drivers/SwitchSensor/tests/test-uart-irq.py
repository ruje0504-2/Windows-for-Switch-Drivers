"""Run the UART loss, inline VHF credit and saturated D0 release regressions."""
from pathlib import Path
import runpy

runner = runpy.run_path(str(Path(__file__).with_name("test-poll-owner.py")))
runner["run"]("hid")
