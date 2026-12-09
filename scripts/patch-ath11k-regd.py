#!/usr/bin/env python3
"""
Patch drivers/net/wireless/ath/ath11k/wmi.c so QCA6390 firmware (whose 2021
built-in 'ID' regdb disables 5 GHz UNII-1/2 channels 36-144) remaps 'ID' to
'SG' (enabling 2.4 GHz ch 1-13 and 5 GHz ch 36-48, 52-144, 149-165).
"""
import sys
from pathlib import Path

p = Path(sys.argv[1])
s = p.read_text()

if "Remap outdated ID regdom" in s:
    print("ath11k wmi.c already patched for ID->SG regdom")
    sys.exit(0)

old = "\tmemcpy(&cmd->new_alpha2, &param->alpha2, 3);"
new = """\t/* Remap outdated ID regdom (2021 QCA6390 fw disables 5GHz ch 36-144) -> SG */
\tif (param->alpha2[0] == 'I' && param->alpha2[1] == 'D') {
\t\tstatic const char sg_alpha2[3] = { 'S', 'G', 0 };

\t\tmemcpy(&cmd->new_alpha2, sg_alpha2, 3);
\t} else {
\t\tmemcpy(&cmd->new_alpha2, &param->alpha2, 3);
\t}"""

assert old in s, "Could not find memcpy(&cmd->new_alpha2, ...) in ath11k wmi.c!"
p.write_text(s.replace(old, new, 1))
print("Patched ath11k wmi.c: remap ID -> SG in ath11k_wmi_send_set_current_country_cmd")
