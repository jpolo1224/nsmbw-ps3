#!/usr/bin/env python3
"""translate.py <unpacked disc>: the game's code as C++, on this computer only (US revision 2).

The same steps as the port's build_from_disc_linux.py --version E2 --experimental-e2, which insists on Linux.
Everything it makes comes from the player's own disc and stays in ext/ (ignored by git)."""
import os, sys, time
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent
PORT = ROOT / 'ext/NSMBWiicompiled'
DISC = Path(sys.argv[1]).resolve()
sys.dont_write_bytecode = True
sys.path.insert(0, str(PORT / 'projects/nsmbw/tools'))
os.environ['PATH'] = str(ROOT / 'tools-local/dotnet') + ':' + os.environ['PATH']
os.environ.update(DOTNET_ROOT=str(ROOT / 'tools-local/dotnet'), DOTNET_CLI_TELEMETRY_OPTOUT='1', DOTNET_NOLOGO='1', NUGET_PACKAGES=str(ROOT / 'tools-local/nuget'), DOTNET_CLI_HOME=str(ROOT / 'tools-local/home'))
os.chdir(PORT)
import build_from_disc_linux as b
from audit_e2_code import audit_code, candidate_map, audit_e2_bases_bss_map
from nsmbw_address_map import AddressMap
code = PORT / 'NSMBW-Versions/E2'
t = time.time()
b.import_code(b.disc_root(DISC, 'E2'), code, 'E2')
b.validate_e2_code(code)
m = AddressMap.load(PORT / 'NSMBW-Maps/address-map.txt').with_e2_bases_bss_correction()
audit_e2_bases_bss_map(m, code)
rows = candidate_map(m, audit_code(code), PORT / 'projects/nsmbw/function_map.txt', PORT / 'projects/nsmbw/native')
(code / 'function_map.candidate.txt').write_text('\n'.join(rows) + '\n')
print('checked, %d functions mapped, %.0f s' % (len(rows), time.time() - t), flush=True)
b.run(sys.executable, b.TOOLS / 'gen_version_tables.py', 'E2', '--candidate-map')
if '--prepare' not in sys.argv: b.translate('E2', 8, True)
print('done, %.0f s' % (time.time() - t))
