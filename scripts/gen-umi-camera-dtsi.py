#!/usr/bin/env python3
"""
Extract and translate all Xiaomi Mi 10 (umi) Qualcomm CamX (Spectra 480) DT nodes
from stock/live.dtb (decompiled to /tmp/stock-live.dts) to mainline ACK 6.18
(/Users/jopvan/umi-ack618/dts/sm8250-xiaomi-umi-camera.dtsi).
"""
import re
import subprocess
import sys

STOCK_DTS = "/tmp/stock-live.dts"
OUT_DTSI = "/Users/jopvan/umi-ack618/dts/sm8250-xiaomi-umi-camera.dtsi"
KONA_CAMCC_H_CMD = ["git", "-C", "/home/jopvan.guest/work/cam-src", "show", "HEAD:include/dt-bindings/clock/qcom,camcc-kona.h"]
SM8250_CAMCC_H = "/home/jopvan.guest/work/ack-6.18/include/dt-bindings/clock/qcom,camcc-sm8250.h"
KONA_GCC_H_CMD = ["git", "-C", "/home/jopvan.guest/work/cam-src", "show", "HEAD:include/dt-bindings/clock/qcom,gcc-kona.h"]
SM8250_GCC_H = "/home/jopvan.guest/work/ack-6.18/include/dt-bindings/clock/qcom,gcc-sm8250.h"


def parse_clock_maps(kona_cmd, sm_path, prefix):
    kona_h = subprocess.check_output(kona_cmd).decode()
    sm_h = open(sm_path).read()
    # Skip *_BCR reset defines so they never collide with clock IDs!
    kona_id_to_name = {}
    for k, v in re.findall(rf"#define\s+({prefix}\w+)\s+(\d+)", kona_h):
        if not k.endswith("_BCR"):
            kona_id_to_name[int(v)] = k
    sm_name_to_id = {}
    for k, v in re.findall(rf"#define\s+({prefix}\w+)\s+(\d+)", sm_h):
        if not k.endswith("_BCR"):
            sm_name_to_id[k] = int(v)
    return kona_id_to_name, sm_name_to_id


def parse_camcc_maps():
    return parse_clock_maps(KONA_CAMCC_H_CMD, SM8250_CAMCC_H, "CAM_CC_")


def parse_gcc_maps():
    return parse_clock_maps(KONA_GCC_H_CMD, SM8250_GCC_H, "GCC_")


def extract_node_at(lines, start_idx_1based):
    """Return (end_idx_1based, text) for node starting at start_idx_1based."""
    depth = 0
    out = []
    for i in range(start_idx_1based - 1, len(lines)):
        line = lines[i]
        out.append(line)
        depth += line.count("{") - line.count("}")
        if depth == 0 and "};" in line:
            return i + 1, "\n".join(out)
    raise RuntimeError(f"Unclosed node at line {start_idx_1based}")


def main():
    kona_id_to_name, sm_name_to_id = parse_camcc_maps()
    gcc_kona_id_to_name, gcc_sm_name_to_id = parse_gcc_maps()
    lines = open(STOCK_DTS).read().splitlines()

    # Build phandle -> (node_name, line_no) map
    ph_to_node = {}
    stack = []
    for i, line in enumerate(lines, 1):
        s = line.strip()
        if s.endswith("{"):
            stack.append((s[:-1].strip(), i))
        elif s == "};":
            if stack:
                stack.pop()
        elif s.startswith("phandle = <"):
            m = re.search(r"<(0x[0-9a-f]+)>", s)
            if m and stack:
                ph_to_node[m.group(1)] = (stack[-1][0], stack[-1][1])

    # Extract all camera nodes under /soc:
    #   L30862..L32565 (cam-req-mgr, csiphy0..5, cci0..1 + sensors/actuators/eeproms/ois,
    #                   cam-smmu, cam-cpas, cam-cdm, cam-isp/csid/ife, cam-icp/a5/ipe/bps,
    #                   cam-jpeg, cam-fd)
    #   plus L39207..L39254 (camera-flash@0..3, cam-res-mgr)
    cam_top_starts = []
    for i, line in enumerate(lines, 1):
        # Depth-2 nodes directly under /soc (two tabs)
        if line.startswith("\t\t") and not line.startswith("\t\t\t") and line.strip().endswith("{"):
            name = line.strip()[:-1].strip()
            if (30860 <= i <= 32590) or (39205 <= i <= 39255):
                cam_top_starts.append((i, name))

    # Assign clean labels to every internal phandle in camera nodes
    internal_ph_labels = {}
    raw_nodes = []
    for start_ln, name in cam_top_starts:
        end_ln, text = extract_node_at(lines, start_ln)
        raw_nodes.append((start_ln, end_ln, name, text))
        # Find all phandles inside this node
        cur_stack = []
        for ln_offset, l in enumerate(text.splitlines()):
            s = l.strip()
            if s.endswith("{"):
                cur_stack.append(s[:-1].strip())
            elif s == "};":
                if cur_stack:
                    cur_stack.pop()
            elif s.startswith("phandle = <"):
                m = re.search(r"<(0x[0-9a-f]+)>", s)
                if m and cur_stack:
                    ph = m.group(1)
                    n = re.sub(r"[^a-zA-Z0-9_]", "_", cur_stack[-1])
                    lbl = f"camx_{n}_{ph[2:]}"
                    internal_ph_labels[ph] = lbl

    # External phandle -> mainline label map
    ext_map = {
        "0x01": "&intc",
        "0x15": "&gcc",
        "0x6c": "&camcc",
        "0x46": "&apps_smmu",
        "0x65": "&tlmm",
        "0x71b": "&pm8150l_gpios",
        "0x680": "&pm8009_gpios",
        "0x16": "&vreg_l5a_0p88",
        "0x80": "&vreg_l9a_1p2",
        "0x17": "&vreg_l12a_1p8",
        "0x2d0": "&vreg_bob",
        "0xae": "&vreg_s8c_1p35",
        "0x3a2": "&vreg_l1f_1p1",
        "0x3a3": "&vreg_l2f_1p3",
        "0x3a4": "&vreg_l3f_1p2",
        "0x3a5": "&vreg_l4f_1p1",
        "0x3a6": "&vreg_l5f_2p8",
        "0x3a7": "&vreg_l6f_2p8",
        "0x3a8": "&vreg_l7f_1p8",
        "0x720": "&camera_wide_vana_ldo",
        "0x71c": "&camera_ultra_wide_vana_ldo",
        "0x721": "&camera_tele_vana_ldo",
        "0x727": "&camera_tele_vdig_ldo",
        "0x72c": "&camera_macro_vana_ldo",
        # GDSC supplies -> dummy fixed regulator (real GDSCs wired via power-domains!)
        "0x255": "&cam_gdsc_dummy",
        "0x26f": "&cam_gdsc_dummy",
        "0x270": "&cam_gdsc_dummy",
        "0x271": "&cam_gdsc_dummy",
        "0x272": "&cam_gdsc_dummy",
        "0x69": "&cam_gdsc_dummy",
        "0x66": "&cam_gdsc_dummy",
        "0x67": "&cam_gdsc_dummy",
        "0x68": "&cam_gdsc_dummy",
        "0xb6": "&cam_gdsc_dummy",
        # TLMM pinctrl states (we emit them below in &tlmm)
        "0x256": "&camx_cci0_active",
        "0x258": "&camx_cci0_suspend",
        "0x257": "&camx_cci1_active",
        "0x259": "&camx_cci1_suspend",
        "0x25a": "&camx_cci2_active",
        "0x25c": "&camx_cci2_suspend",
        "0x25b": "&camx_cci3_active",
        "0x25d": "&camx_cci3_suspend",
        "0x488": "&camx_mclk0_active",
        "0x489": "&camx_mclk0_suspend",
        "0x48c": "&camx_mclk2_active",
        "0x48d": "&camx_mclk2_suspend",
        "0x48e": "&camx_mclk3_active",
        "0x48f": "&camx_mclk3_suspend",
        "0x490": "&camx_mclk4_active",
        "0x491": "&camx_mclk4_suspend",
        "0x498": "&camx_rear_aux_active",
        "0x499": "&camx_rear_aux_suspend",
        "0x4a0": "&camx_sensor3_active",
        "0x4a1": "&camx_sensor3_suspend",
        # PM8009 GPIO pinctrl states
        "0x722": "&camx_pm8009_cam0_reset",
        "0x72d": "&camx_pm8009_cam3_reset",
        "0x730": "&camx_pm8009_cam4_reset",
        "0x731": "&camx_pm8009_cam4_vdig",
    }

    # Extract exact stock TLMM & PM8009 pinctrl blocks to recreate cleanly
    tlmm_pin_phs = [
        ("0x256", "camx_cci0_active"), ("0x258", "camx_cci0_suspend"),
        ("0x257", "camx_cci1_active"), ("0x259", "camx_cci1_suspend"),
        ("0x25a", "camx_cci2_active"), ("0x25c", "camx_cci2_suspend"),
        ("0x25b", "camx_cci3_active"), ("0x25d", "camx_cci3_suspend"),
        ("0x488", "camx_mclk0_active"), ("0x489", "camx_mclk0_suspend"),
        ("0x48c", "camx_mclk2_active"), ("0x48d", "camx_mclk2_suspend"),
        ("0x48e", "camx_mclk3_active"), ("0x48f", "camx_mclk3_suspend"),
        ("0x490", "camx_mclk4_active"), ("0x491", "camx_mclk4_suspend"),
        ("0x498", "camx_rear_aux_active"), ("0x499", "camx_rear_aux_suspend"),
        ("0x4a0", "camx_sensor3_active"), ("0x4a1", "camx_sensor3_suspend"),
    ]
    tlmm_pinctrl_out = []
    for ph, lbl in tlmm_pin_phs:
        _, ln = ph_to_node[ph]
        _, txt = extract_node_at(lines, ln)
        # Convert stock mux+config subnodes into flat mainline TLMM pinctrl format
        pins_m = re.search(r'pins = ([^;]+);', txt)
        func_m = re.search(r'function = ([^;]+);', txt)
        ds_m = re.search(r'drive-strength = <(0x[0-9a-f]+)>;', txt)
        bias = "bias-disable;"
        if "bias-pull-up;" in txt:
            bias = "bias-pull-up;"
        elif "bias-pull-down;" in txt:
            bias = "bias-pull-down;"
        pins_str = pins_m.group(1).replace("\\0", '", "') if pins_m else '"gpio0"'
        func_str = func_m.group(1) if func_m else '"gpio"'
        ds_val = int(ds_m.group(1), 16) if ds_m else 2
        tlmm_pinctrl_out.append(
            f"\t{lbl}: {lbl} {{\n"
            f"\t\tpins = {pins_str};\n"
            f"\t\tfunction = {func_str};\n"
            f"\t\tdrive-strength = <{ds_val}>;\n"
            f"\t\t{bias}\n"
            f"\t}};"
        )

    pm8009_pin_phs = [
        ("0x722", "camx_pm8009_cam0_reset", "gpio2"),
        ("0x72d", "camx_pm8009_cam3_reset", "gpio3"),
        ("0x730", "camx_pm8009_cam4_reset", "gpio4"),
        ("0x731", "camx_pm8009_cam4_vdig", "gpio1"),
    ]
    pm8009_pinctrl_out = []
    for ph, lbl, pin in pm8009_pin_phs:
        pm8009_pinctrl_out.append(
            f"\t{lbl}: {lbl} {{\n"
            f"\t\tpins = \"{pin}\";\n"
            f"\t\tfunction = \"normal\";\n"
            f"\t\toutput-low;\n"
            f"\t\tbias-disable;\n"
            f"\t\tpower-source = <0>;\n"
            f"\t}};"
        )

    def translate_clocks(val_str):
        toks = re.findall(r"0x[0-9a-f]+", val_str)
        out = []
        i = 0
        while i + 1 < len(toks):
            ph, cid_hex = toks[i], toks[i + 1]
            cid = int(cid_hex, 16)
            if ph == "0x6c":
                cname = kona_id_to_name.get(cid)
                if cname and cname in sm_name_to_id:
                    out.append(f"<&camcc {cname}>")
                else:
                    out.append(f"<&camcc {cid}>")
            elif ph == "0x15":
                gname = gcc_kona_id_to_name.get(cid)
                if gname == "GCC_CAMERA_AHB_CLK":
                    # Mainline gcc-sm8250.c permanently enables GCC_CAMERA_AHB_CLK at probe
                    # (qcom_branch_set_clk_en) and leaves its clock slot NULL; use fixed-clock dummy.
                    out.append("<&cam_ahb_dummy_clk>")
                elif gname and gname in gcc_sm_name_to_id:
                    out.append(f"<&gcc {gname}>")
                else:
                    out.append(f"<&gcc {cid}>")
            else:
                lbl = ext_map.get(ph, ph)
                out.append(f"<{lbl} {cid}>")
            i += 2
        return ", ".join(out)

    def translate_node_text(text, is_top_soc=True):
        out_lines = []
        node_lines = text.splitlines()
        # Track node depth inside this block to know if `reg =` is top-level under &soc (2-cell)
        depth = 0
        cur_node_name = ""
        # Check which power-domain GDSC this top-level node uses
        gdsc_pd = None
        if "0x26f" in text:
            gdsc_pd = "IFE_0_GDSC"
        elif "0x270" in text:
            gdsc_pd = "IFE_1_GDSC"
        elif "0x271" in text:
            gdsc_pd = "IPE_0_GDSC"
        elif "0x272" in text:
            gdsc_pd = "BPS_GDSC"
        elif "0x255" in text:
            gdsc_pd = "TITAN_TOP_GDSC"

        # Pre-scan phandle -> label for node headers
        ph_by_header_idx = {}
        stack_idx = []
        for idx, l in enumerate(node_lines):
            s = l.strip()
            if s.endswith("{"):
                stack_idx.append(idx)
            elif s == "};":
                if stack_idx:
                    stack_idx.pop()
            elif s.startswith("phandle = <"):
                m = re.search(r"<(0x[0-9a-f]+)>", s)
                if m and stack_idx and m.group(1) in internal_ph_labels:
                    ph_by_header_idx[stack_idx[-1]] = internal_ph_labels[m.group(1)]

        for idx, l in enumerate(node_lines):
            s = l.strip()
            indent = l[: len(l) - len(l.lstrip("\t"))]
            # Adjust indent so top-level under &soc has 1 tab
            if indent.startswith("\t\t"):
                indent = indent[1:]

            if s.endswith("{"):
                depth += 1
                cur_node_name = s[:-1].strip()
                # Avoid colliding with mainline cci@ac4f000 / cci@ac50000 or ABL DTBO qcom,cam-res-mgr
                node_hdr = cur_node_name
                if node_hdr == "qcom,cam-res-mgr":
                    node_hdr = "qcom,cam-res-mgr-umi"
                if idx in ph_by_header_idx:
                    out_lines.append(f"{indent}{ph_by_header_idx[idx]}: {node_hdr} {{")
                else:
                    out_lines.append(f"{indent}{node_hdr} {{")
                if depth == 1 and gdsc_pd and is_top_soc:
                    out_lines.append(f"{indent}\tpower-domains = <&camcc {gdsc_pd}>;")
                elif depth == 2 and is_top_soc and any(
                    node_hdr.startswith(p) for p in ("qcom,cam-sensor-umi@", "qcom,eeprom@", "qcom,ois@")
                ):
                    out_lines.append(f"{indent}\tpower-domains = <&camcc TITAN_TOP_GDSC>;")
                continue

            if s == "};":
                depth -= 1
                out_lines.append(f"{indent}}};")
                continue

            # Drop raw phandle = <0x...>; (DTC assigns automatically from labels)
            if s.startswith("phandle = <"):
                continue

            # Drop stock-only bus/msm-bus/qcom,tbu/qcom,iommu-fault properties that reference unmapped phandles
            if any(s.startswith(p) for p in (
                "qcom,msm-bus,", "qcom,tbu", "qcom,src-id", "qcom,dst-id",
                "qcom,bus-", "qcom,cam-cx-ipeak", "qcom,cam-ahb-bus",
            )) or "cam_res_mgr_default" in s:
                continue

            # Convert \0 string lists to "a", "b"
            if '\\0' in s and ' = "' in s:
                k, v = s.split(" = ", 1)
                v = v.replace('\\0', '", "')
                out_lines.append(f"{indent}{k} = {v}")
                continue

            # Convert top-level 1-cell reg = <addr size ...> to 2-cell <0 addr 0 size ...>
            if depth == 1 and is_top_soc and s.startswith("reg = <"):
                toks = re.findall(r"0x[0-9a-f]+", s)
                if len(toks) >= 2 and len(toks) % 2 == 0:
                    pairs = []
                    for k in range(0, len(toks), 2):
                        pairs.append(f"<0x0 {toks[k]} 0x0 {toks[k+1]}>")
                    out_lines.append(f"{indent}reg = {', '.join(pairs)};")
                    continue

            # Convert clocks = <...>
            if s.startswith("clocks = <"):
                m = re.search(r"<([^>]+)>", s)
                if m:
                    out_lines.append(f"{indent}clocks = {translate_clocks(m.group(1))};")
                    continue

            # Convert iommus = <0x46 sid mask ...> -> <&apps_smmu sid mask>
            if s.startswith("iommus = <"):
                toks = re.findall(r"0x[0-9a-f]+", s)
                items = []
                i = 0
                while i + 2 < len(toks):
                    items.append(f"<&apps_smmu {toks[i+1]} {toks[i+2]}>")
                    i += 3
                if items:
                    out_lines.append(f"{indent}iommus = {', '.join(items)};")
                continue

            # Convert interrupts-extended or interrupt-parent
            if s.startswith("interrupt-parent = <"):
                out_lines.append(f"{indent}interrupt-parent = <&intc>;")
                continue

            # Convert memory-region = <0x25e> (pil_camera_region@86200000) -> <&camera_mem>
            if s.startswith("memory-region = <0x25e>"):
                out_lines.append(f"{indent}memory-region = <&camera_mem>;")
                continue

            # Convert pinctrl-N = <ph1 ph2 ...>
            if re.match(r"pinctrl-\d+\s*=\s*<", s):
                k = s.split("=")[0].strip()
                toks = re.findall(r"0x[0-9a-f]+", s)
                mapped = [f"<{ext_map[t]}>" for t in toks if t in ext_map]
                # Stock 108MP s5khmx (qcom,cam-sensor-umi@1 / eeprom@1) relies on cam_res_mgr for MCLK1 (gpio95)
                if cur_node_name in ("qcom,cam-sensor-umi@1", "qcom,eeprom@1"):
                    if k == "pinctrl-0" and "<&camx_mclk1_active>" not in mapped:
                        mapped.insert(0, "<&camx_mclk1_active>")
                    elif k == "pinctrl-1" and "<&camx_mclk1_suspend>" not in mapped:
                        mapped.insert(0, "<&camx_mclk1_suspend>")
                if mapped:
                    out_lines.append(f"{indent}{k} = {', '.join(mapped)};")
                continue

            # Convert *-supply = <ph>
            if "-supply = <" in s:
                k = s.split("=")[0].strip()
                m = re.search(r"<(0x[0-9a-f]+)>", s)
                if m:
                    lbl = ext_map.get(m.group(1), "&cam_gdsc_dummy")
                    out_lines.append(f"{indent}{k} = <{lbl}>;")
                continue

            # Convert gpios / *-gpios = <ph pin flags ...>
            if re.match(r"(?:[a-zA-Z0-9_-]+-)?gpios\s*=\s*<", s):
                k = s.split("=")[0].strip()
                toks = re.findall(r"0x[0-9a-f]+", s)
                items = []
                i = 0
                while i + 2 < len(toks):
                    ph, pin_hex, flg_hex = toks[i], toks[i + 1], toks[i + 2]
                    lbl = ext_map.get(ph, "&tlmm")
                    pin = int(pin_hex, 16)
                    flg = int(flg_hex, 16)
                    items.append(f"<{lbl} {pin} {flg}>")
                    i += 3
                if items:
                    out_lines.append(f"{indent}{k} = {', '.join(items)};")
                continue

            # Convert internal phandle references (cci-master / cam_smmu / actuator-src / ois-src / eeprom-src / led-flash-src / csiphy-sd-index / etc.)
            if any(s.startswith(p) for p in (
                "actuator-src = <", "ois-src = <", "eeprom-src = <", "led-flash-src = <",
                "qcom,cam-smmu = <", "qcom,cdm-intf = <", "qcom,cpas-cdm = <",
            )):
                k = s.split("=")[0].strip()
                toks = re.findall(r"0x[0-9a-f]+", s)
                mapped = []
                for t in toks:
                    if t in internal_ph_labels:
                        mapped.append(f"<&{internal_ph_labels[t]}>")
                    elif t in ext_map:
                        mapped.append(f"<{ext_map[t]}>")
                if mapped:
                    out_lines.append(f"{indent}{k} = {', '.join(mapped)};")
                continue

            # Convert flash-source / torch-source / switch-source phandles
            if s.startswith("flash-source = <"):
                out_lines.append(f"{indent}flash-source = <&cam_flash_src_0>, <&cam_flash_src_1>;")
                continue
            if s.startswith("torch-source = <"):
                out_lines.append(f"{indent}torch-source = <&cam_torch_src_0>, <&cam_torch_src_1>;")
                continue
            if s.startswith("switch-source = <"):
                out_lines.append(f"{indent}switch-source = <&cam_switch_src>;")
                continue

            # Pass through everything else (round 2.850V -> 2.856V exact 8mV PM8009 step)
            out_lines.append(f"{indent}{s.replace('0x2b7cd0', '0x2b9440')}")

        return "\n".join(out_lines)

    # Assemble final DTSI
    parts = [
        "// SPDX-License-Identifier: GPL-2.0-only",
        "/*",
        " * Qualcomm CamX (Spectra 480) camera subsystem DT for Xiaomi Mi 10 (umi, SM8250).",
        " * Auto-extracted from stock/live.dtb and mapped to ACK 6.18 mainline labels.",
        " */",
        "",
        "/* Disable mainline camss/cci0/cci1 so they do not conflict with CamX */",
        "&camss { status = \"disabled\"; };",
        "&cci0 { status = \"disabled\"; };",
        "&cci1 { status = \"disabled\"; };",
        "&camcc { status = \"okay\"; };",
        "",
        "/* Add PM8009 LDO1/LDO3/LDO4 camera rails and widen LDO2/LDO5/LDO6 to stock ranges */",
        "&vreg_l2f_1p3 { regulator-min-microvolt = <1056000>; regulator-max-microvolt = <1304000>; };",
        "&vreg_l5f_2p8 { regulator-min-microvolt = <2800000>; regulator-max-microvolt = <3000000>; };",
        "&vreg_l6f_2p8 { regulator-min-microvolt = <2800000>; regulator-max-microvolt = <3000000>; };",
        "&apps_rsc {",
        "\tregulators-2 {",
        "\t\tvreg_l1f_1p1: ldo1 {",
        "\t\t\tregulator-name = \"vreg_l1f_1p1\";",
        "\t\t\tregulator-min-microvolt = <1104000>;",
        "\t\t\tregulator-max-microvolt = <1104000>;",
        "\t\t\tregulator-initial-mode = <RPMH_REGULATOR_MODE_HPM>;",
        "\t\t};",
        "\t\tvreg_l3f_1p2: ldo3 {",
        "\t\t\tregulator-name = \"vreg_l3f_1p2\";",
        "\t\t\tregulator-min-microvolt = <1056000>;",
        "\t\t\tregulator-max-microvolt = <1200000>;",
        "\t\t\tregulator-initial-mode = <RPMH_REGULATOR_MODE_HPM>;",
        "\t\t};",
        "\t\tvreg_l4f_1p1: ldo4 {",
        "\t\t\tregulator-name = \"vreg_l4f_1p1\";",
        "\t\t\tregulator-min-microvolt = <1104000>;",
        "\t\t\tregulator-max-microvolt = <1104000>;",
        "\t\t\tregulator-initial-mode = <RPMH_REGULATOR_MODE_HPM>;",
        "\t\t};",
        "\t};",
        "};",
        "",
        "/ {",
        "\t/* Fixed dummy clock for GCC_CAMERA_AHB_CLK (permanently enabled by gcc-sm8250.c) */",
        "\tcam_ahb_dummy_clk: cam-ahb-dummy-clk {",
        "\t\tcompatible = \"fixed-clock\";",
        "\t\t#clock-cells = <0>;",
        "\t\tclock-frequency = <19200000>;",
        "\t};",
        "",
        "\t/* Dummy supply for legacy 4.19 GDSC/CX regulator lookups (real GDSCs use power-domains) */",
        "\tcam_gdsc_dummy: cam-gdsc-dummy-regulator {",
        "\t\tcompatible = \"regulator-fixed\";",
        "\t\tregulator-name = \"cam_gdsc_dummy\";",
        "\t\tregulator-min-microvolt = <1000000>;",
        "\t\tregulator-max-microvolt = <1000000>;",
        "\t\tregulator-always-on;",
        "\t};",
        "",
        "\t/* Camera flash/torch/switch LED trigger descriptors for qcom,camera-flash-umi@0..3 */",
        "\tcam_flash_src_0: cam-flash-src-0 {",
        "\t\tqcom,default-led-trigger = \"flash0_trigger\";",
        "\t\tqcom,max-current = <1500>;",
        "\t\tqcom,current-ma = <1000>;",
        "\t\tqcom,duration-ms = <1280>;",
        "\t};",
        "\tcam_flash_src_1: cam-flash-src-1 {",
        "\t\tqcom,default-led-trigger = \"flash1_trigger\";",
        "\t\tqcom,max-current = <1500>;",
        "\t\tqcom,current-ma = <1000>;",
        "\t\tqcom,duration-ms = <1280>;",
        "\t};",
        "\tcam_torch_src_0: cam-torch-src-0 {",
        "\t\tqcom,default-led-trigger = \"torch0_trigger\";",
        "\t\tqcom,max-current = <500>;",
        "\t\tqcom,current-ma = <300>;",
        "\t};",
        "\tcam_torch_src_1: cam-torch-src-1 {",
        "\t\tqcom,default-led-trigger = \"torch1_trigger\";",
        "\t\tqcom,max-current = <500>;",
        "\t\tqcom,current-ma = <300>;",
        "\t};",
        "\tcam_switch_src: cam-switch-src {",
        "\t\tqcom,default-led-trigger = \"switch2_trigger\";",
        "\t};",
        "",
        "\tcamera_wide_vana_ldo: camera-wide-vana-ldo {",
        "\t\tcompatible = \"regulator-fixed\";",
        "\t\tregulator-name = \"camera_wide_vana_ldo\";",
        "\t\tregulator-min-microvolt = <2800000>;",
        "\t\tregulator-max-microvolt = <2800000>;",
        "\t\tstartup-delay-us = <135>;",
        "\t\tenable-active-high;",
        "\t\tgpio = <&pm8150l_gpios 1 GPIO_ACTIVE_HIGH>;",
        "\t\tvin-supply = <&vreg_bob>;",
        "\t};",
        "",
        "\tcamera_ultra_wide_vana_ldo: camera-ultra-wide-vana-ldo {",
        "\t\tcompatible = \"regulator-fixed\";",
        "\t\tregulator-name = \"camera_ultra_wide_vana_ldo\";",
        "\t\tregulator-min-microvolt = <2800000>;",
        "\t\tregulator-max-microvolt = <2800000>;",
        "\t\tstartup-delay-us = <135>;",
        "\t\tenable-active-high;",
        "\t\tgpio = <&pm8150l_gpios 3 GPIO_ACTIVE_HIGH>;",
        "\t\tvin-supply = <&vreg_bob>;",
        "\t};",
        "",
        "\tcamera_tele_vana_ldo: camera-tele-vana-ldo {",
        "\t\tcompatible = \"regulator-fixed\";",
        "\t\tregulator-name = \"camera_tele_vana_ldo\";",
        "\t\tregulator-min-microvolt = <2800000>;",
        "\t\tregulator-max-microvolt = <2800000>;",
        "\t\tstartup-delay-us = <135>;",
        "\t\tenable-active-high;",
        "\t\tgpio = <&pm8150l_gpios 4 GPIO_ACTIVE_HIGH>;",
        "\t\tvin-supply = <&vreg_bob>;",
        "\t};",
        "",
        "\tcamera_tele_vdig_ldo: camera-tele-vdig-ldo {",
        "\t\tcompatible = \"regulator-fixed\";",
        "\t\tregulator-name = \"camera_tele_vdig_ldo\";",
        "\t\tregulator-min-microvolt = <1200000>;",
        "\t\tregulator-max-microvolt = <1200000>;",
        "\t\tstartup-delay-us = <135>;",
        "\t\tenable-active-high;",
        "\t\tgpio = <&pm8009_gpios 1 GPIO_ACTIVE_HIGH>;",
        "\t\tvin-supply = <&vreg_s8c_1p35>;",
        "\t};",
        "",
        "\tcamera_macro_vana_ldo: camera-macro-vana-ldo {",
        "\t\tcompatible = \"regulator-fixed\";",
        "\t\tregulator-name = \"camera_macro_vana_ldo\";",
        "\t\tregulator-min-microvolt = <2800000>;",
        "\t\tregulator-max-microvolt = <2800000>;",
        "\t\tstartup-delay-us = <135>;",
        "\t\tenable-active-high;",
        "\t\tgpio = <&pm8150l_gpios 5 GPIO_ACTIVE_HIGH>;",
        "\t\tvin-supply = <&vreg_bob>;",
        "\t};",
        "};",
        "",
        "&tlmm {",
        "\n".join(tlmm_pinctrl_out),
        "\tcamx_mclk1_active: camx_mclk1_active {",
        "\t\tpins = \"gpio95\";",
        "\t\tfunction = \"cam_mclk\";",
        "\t\tdrive-strength = <2>;",
        "\t\tbias-disable;",
        "\t};",
        "\tcamx_mclk1_suspend: camx_mclk1_suspend {",
        "\t\tpins = \"gpio95\";",
        "\t\tfunction = \"gpio\";",
        "\t\tdrive-strength = <2>;",
        "\t\tbias-pull-down;",
        "\t};",
        "};",
        "",
        "&pm8009_gpios {",
        "\n".join(pm8009_pinctrl_out),
        "};",
        "",
        "&soc {",
    ]

    for start_ln, end_ln, name, text in raw_nodes:
        parts.append(translate_node_text(text, is_top_soc=True))
        parts.append("")

    parts.append("};")
    parts.append("")

    with open(OUT_DTSI, "w") as f:
        f.write("\n".join(parts))

    print(f"Wrote {OUT_DTSI}: {len(raw_nodes)} top-level camera nodes")


if __name__ == "__main__":
    main()
