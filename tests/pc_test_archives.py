"""Optional local fixtures. The manager never imports these files on startup."""
from pathlib import Path

ROOT = Path(__file__).resolve().parent
BUNDLED = ROOT.parents[1] / "release137-mods"
PACKAGE=BUNDLED/"VST-ElevenMods-1.0.5.zip"
SEEDS = ["VSTPractice_1.2.6.zip","VSTSettingsPanel_1.0.6.zip","VSTRandomCourse_1.3.3.zip"]

