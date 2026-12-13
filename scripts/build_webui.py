import os
import sys
import subprocess
import time
import re

import gzip
import hashlib
import json

try:
    script_path = __file__
except NameError:
    # Running inside SCons / PlatformIO
    script_path = os.path.abspath("scripts/build_webui.py")

script_dir = os.path.dirname(os.path.abspath(script_path))
repo_dir = os.path.dirname(script_dir)
input_file = os.path.join(repo_dir, "data", "index.html")
output_file = os.path.join(repo_dir, "src", "api", "WebUI.h")

if not os.path.exists(input_file):
    print(f"Error: {input_file} not found.")
    sys.exit(1)

# Validate inline JavaScript and Hardware Isolation in data/index.html before bundling
try:
    with open(input_file, "r", encoding="utf-8") as f:
        html_text = f.read()

    # Hardware Isolation Verification (Architectural Invariant 8.4)
    FORBIDDEN_RPI_TERMS = [
        'id="hw-slowdown"',
        'id="hw-mapping"',
        'id="hw-disable-pulsing"',
        'id="hw-pwm-lsb"',
        'id="hw-multiplexing"',
        'Slowdown for fast Pi',
        'Raspberry Pi 40-Pin GPIO Options',
    ]
    for term in FORBIDDEN_RPI_TERMS:
        if term in html_text:
            print(f"❌ FATAL ERROR: Raspberry Pi hardware setting '{term}' detected in {input_file}!")
            print("ESP32 WebUI must NEVER contain Raspberry Pi hardware settings.")
            print("See Architectural Invariant 8. Aborting build.")
            sys.exit(1)

    REQUIRED_ESP32_TERMS = [
        "hw-caps-grid",
        "hw-screen-rotation",
        "hw-gyro-autorotate",
        "btn-gyro-calibrate",
        "hw-driver-chip",
        "hw-color-depth",
        "hw-row-addr-type",
        "hw-latch-blanking",
        "hw-clk-phase",
        "hw-signal-damping",
        "hw-render-pipeline",
    ]
    for term in REQUIRED_ESP32_TERMS:
        if term not in html_text:
            print(f"❌ FATAL ERROR: Required ESP32 hardware setting '{term}' missing from {input_file}!")
            print("See Architectural Invariant 8. Aborting build.")
            sys.exit(1)

    parts = html_text.split("<script>")
    for idx, part in enumerate(parts[1:], 1):
        script_code = part.split("</script>")[0]
        res = subprocess.run(["node", "--check", "-"], input=script_code, text=True, capture_output=True)
        if res.returncode != 0:
            print(f"❌ JavaScript SyntaxError detected in {input_file} (script block {idx}):")
            print(res.stderr)
            sys.exit(1)
    print("✅ All JavaScript script blocks and Hardware Isolation in data/index.html passed validation.")
except FileNotFoundError:
    pass # node not found in environment

def _minify_js_tokens_safe(js):
    tokens = []
    i, n = 0, len(js)
    code_start = 0
    prev_non_ws = ''
    regex_preceders = set('=(,[!&|:?;+-*%^~<>/{}\n')
    while i < n:
        c = js[i]
        if c in ("'", '"'):
            if i > code_start:
                tokens.append(('code', js[code_start:i]))
            q = c
            j = i + 1
            while j < n:
                if js[j] == '\\':
                    j += 2
                    continue
                if js[j] == q:
                    j += 1
                    break
                j += 1
            tokens.append(('lit', js[i:j]))
            prev_non_ws = q
            i = code_start = j
            continue
        if c == '`':
            if i > code_start:
                tokens.append(('code', js[code_start:i]))
            j = i + 1
            depth = 0
            while j < n:
                if js[j] == '\\':
                    j += 2
                    continue
                if js[j] == '`' and depth == 0:
                    j += 1
                    break
                if js[j:j + 2] == '${':
                    depth += 1
                    j += 2
                    continue
                if js[j] == '}' and depth > 0:
                    depth -= 1
                j += 1
            tokens.append(('lit', js[i:j]))
            prev_non_ws = '`'
            i = code_start = j
            continue
        if c == '/':
            if i + 1 < n and js[i + 1] == '/':
                if i > code_start:
                    tokens.append(('code', js[code_start:i]))
                j = js.find('\n', i + 2)
                i = code_start = (n if j < 0 else j)
                continue
            if i + 1 < n and js[i + 1] == '*':
                if i > code_start:
                    tokens.append(('code', js[code_start:i]))
                j = js.find('*/', i + 2)
                i = code_start = (n if j < 0 else j + 2)
                tokens.append(('code', ' '))
                continue
            if prev_non_ws in regex_preceders:
                if i > code_start:
                    tokens.append(('code', js[code_start:i]))
                j = i + 1
                in_cc = False
                while j < n:
                    if js[j] == '\\':
                        j += 2
                        continue
                    if js[j] == '[':
                        in_cc = True
                    elif js[j] == ']':
                        in_cc = False
                    elif js[j] == '/' and not in_cc:
                        j += 1
                        while j < n and js[j].isalpha():
                            j += 1
                        break
                    elif js[j] == '\n':
                        break
                    j += 1
                tokens.append(('lit', js[i:j]))
                prev_non_ws = '/'
                i = code_start = j
                continue
        if c not in ' \t\r\n':
            prev_non_ws = c
        i += 1
    if code_start < n:
        tokens.append(('code', js[code_start:n]))

    out = []
    for kind, txt in tokens:
        if kind == 'lit':
            out.append(txt)
        else:
            txt = re.sub(r'[ \t]+', ' ', txt)
            txt = re.sub(r' *([{}();,:?=\[\]<>!&|*]) *', r'\1', txt)
            txt = re.sub(r'([{};,])\n+', r'\1', txt)
            txt = re.sub(r'\n+([}\]])', r'\1', txt)
            txt = re.sub(r'\n{2,}', '\n', txt)
            out.append(txt)
    return ''.join(out).strip()

def _pack_i18n_translations_lossless(content):
    """
    Pack `const translations = { en: {...}, fr: {...}, es: {...} };` into a row-wise table
    `[[key, enVal, frVal, esVal], ...]` reconstructed at page load.
    Because each language block is ~100 KB (> DEFLATE's 32 KB sliding window), storing 3 separate
    objects prevents gzip from deduplicating 1,100+ repeated key identifiers and shared terms.
    Row-wise packing keeps `data/index.html` untouched while saving ~15.6 KB of PROGMEM Flash.
    """
    m_decl = re.search(r'\bconst\s+translations\s*=\s*\{', content)
    if not m_decl:
        return content
    decl_start = m_decl.start()
    brace_open = m_decl.end() - 1
    depth, idx, n = 1, brace_open + 1, len(content)
    while idx < n and depth > 0:
        ch = content[idx]
        if ch in ('"', "'"):
            q = ch
            idx += 1
            while idx < n:
                if content[idx] == '\\':
                    idx += 2
                    continue
                if content[idx] == q:
                    break
                idx += 1
        elif ch == '/' and idx + 1 < n and content[idx + 1] == '/':
            nl = content.find('\n', idx + 2)
            idx = n if nl < 0 else nl
            continue
        elif ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
        idx += 1
    if depth != 0:
        return content
    end_pos = idx
    while end_pos < n and content[end_pos] in ' \t':
        end_pos += 1
    has_semi = end_pos < n and content[end_pos] == ';'
    if has_semi:
        end_pos += 1

    orig_stmt = content[decl_start:end_pos]
    inner = content[brace_open + 1:idx - 1]

    def extract_lang_map(src, lang):
        lm = re.search(r'(?m)^\s*%s\s*:\s*\{' % lang, src)
        if not lm:
            return None
        d, p = 1, lm.end()
        while p < len(src) and d > 0:
            c2 = src[p]
            if c2 in ('"', "'"):
                q2 = c2
                p += 1
                while p < len(src):
                    if src[p] == '\\':
                        p += 2
                        continue
                    if src[p] == q2:
                        break
                    p += 1
            elif c2 == '/' and p + 1 < len(src) and src[p + 1] == '/':
                nl2 = src.find('\n', p + 2)
                p = len(src) if nl2 < 0 else nl2
                continue
            elif c2 == '{':
                d += 1
            elif c2 == '}':
                d -= 1
            p += 1
        if d != 0:
            return None
        kv = {}
        for raw_line in src[lm.end():p - 1].splitlines():
            line = raw_line.strip()
            if not line or line.startswith('//'):
                continue
            km = re.match(r'^([A-Za-z0-9_]+)\s*:\s*("(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\')\s*,?$', line)
            if not km:
                return None
            kv[km.group(1)] = km.group(2)
        return kv

    en_map = extract_lang_map(inner, 'en')
    fr_map = extract_lang_map(inner, 'fr')
    es_map = extract_lang_map(inner, 'es')
    if not en_map or not fr_map or not es_map:
        return content
    if set(en_map.keys()) != set(fr_map.keys()) or set(en_map.keys()) != set(es_map.keys()):
        return content

    def _decode_js_string_literal(lit):
        if len(lit) < 2 or lit[0] != lit[-1] or lit[0] not in ('"', "'"):
            return None
        body = lit[1:-1]
        out_chars = []
        i, m = 0, len(body)
        while i < m:
            ch = body[i]
            if ch != '\\':
                out_chars.append(ch)
                i += 1
                continue
            if i + 1 >= m:
                return None
            esc = body[i + 1]
            if esc in ('"', "'", '\\', '/'):
                out_chars.append(esc)
                i += 2
            elif esc == 'n':
                out_chars.append('\n')
                i += 2
            elif esc == 'r':
                out_chars.append('\r')
                i += 2
            elif esc == 't':
                out_chars.append('\t')
                i += 2
            elif esc == 'u' and i + 6 <= m:
                try:
                    out_chars.append(chr(int(body[i + 2:i + 6], 16)))
                except ValueError:
                    return None
                i += 6
            else:
                return None
        return ''.join(out_chars)

    def _encode_js_string_raw(s):
        return '"' + (
            s.replace('\\', '\\\\')
             .replace('"', '\\"')
             .replace('\n', '\\n')
             .replace('\r', '\\r')
             .replace('\u2028', '\\u2028')
             .replace('\u2029', '\\u2029')
             .replace('</', '<\\/')
        ) + '"'

    sorted_keys = sorted(en_map.keys())
    ctrl_delims = ('\x1c', '\x1d', '\x1e', '\x1f')
    decoded_rows = []
    can_pack_delimited = True
    for k in sorted_keys:
        e_val = _decode_js_string_literal(en_map[k])
        f_val = _decode_js_string_literal(fr_map[k])
        s_val = _decode_js_string_literal(es_map[k])
        if e_val is None or f_val is None or s_val is None:
            can_pack_delimited = False
            break
        if any(d in field for field in (k, e_val, f_val, s_val) for d in ctrl_delims):
            can_pack_delimited = False
            break
        f_tok = '\x1c' if f_val == e_val else f_val
        s_tok = '\x1c' if s_val == e_val else ('\x1d' if s_val == f_val else s_val)
        decoded_rows.append(f'{k}\x1f{e_val}\x1f{f_tok}\x1f{s_tok}')

    if can_pack_delimited:
        blob = '\x1e'.join(decoded_rows)
        packed_stmt = (
            'const translations=(()=>{const o={en:{},fr:{},es:{}};'
            + _encode_js_string_raw(blob)
            + '.split("\\x1e").forEach(l=>{const r=l.split("\\x1f"),k=r[0],e=r[1],f=r[2]==="\\x1c"?e:r[2];'
            + 'o.en[k]=e;o.fr[k]=f;o.es[k]=r[3]==="\\x1c"?e:r[3]==="\\x1d"?f:r[3]});return o})();'
        )
    else:
        rows = []
        for k in sorted_keys:
            en_lit = en_map[k]
            fr_lit = '0' if fr_map[k] == en_lit else fr_map[k]
            es_lit = '0' if es_map[k] == en_lit else es_map[k]
            rows.append(f'[{json.dumps(k)},{en_lit},{fr_lit},{es_lit}]')
        packed_stmt = (
            'const translations=(()=>{const o={en:{},fr:{},es:{}};['
            + ','.join(rows)
            + '].forEach(r=>{const k=r[0],e=r[1];o.en[k]=e;o.fr[k]=r[2]===0?e:r[2];o.es[k]=r[3]===0?e:r[3]});return o})();'
        )

    try:
        verify_js = (
            "const assert=require('assert');"
            f"const a=(()=>{{{orig_stmt};return translations}})();"
            f"const b=(()=>{{{packed_stmt};return translations}})();"
            "assert.deepStrictEqual(a,b);"
        )
        chk = subprocess.run(["node", "-"], input=verify_js, text=True, capture_output=True)
        if chk.returncode != 0:
            print(f"⚠️ Warning: i18n pack equivalence check failed, keeping unpacked translations:\n{chk.stderr}")
            return content
    except FileNotFoundError:
        pass

    return content[:decl_start] + packed_stmt + content[end_pos:], set(en_map.keys())

def minify_webui(content):
    packed_res = _pack_i18n_translations_lossless(content)
    if isinstance(packed_res, tuple):
        content, verified_i18n_keys = packed_res
    else:
        content, verified_i18n_keys = packed_res, set()
    # Strip HTML comments (preserves potential conditional comments)
    content = re.sub(r'<!--(?!\s*#(?:[if|endif|else|elif]))[\s\S]*?-->', '', content)
    # Strip redundant leaf text inside HTML tags whose data-i18n key is verified in EN/FR/ES
    # (`setLanguage()` populates all `[data-i18n]` synchronously on DOMContentLoaded).
    if verified_i18n_keys:
        script_idx = content.find('<script')
        if script_idx > 0:
            html_head_body = content[:script_idx]
            def _strip_leaf_i18n(m):
                open_tag, key, text, close_tag = m.group(1), m.group(2), m.group(3), m.group(4)
                if key in verified_i18n_keys and '<' not in text and '>' not in text and not open_tag.lower().startswith('<title'):
                    return f'{open_tag}{close_tag}'
                return m.group(0)
            html_head_body = re.sub(
                r'(<[a-zA-Z0-9]+\b[^>]*\bdata-i18n="([A-Za-z0-9_]+)"[^>]*>)([^<]+)(</[a-zA-Z0-9]+>)',
                _strip_leaf_i18n,
                html_head_body,
            )
            html_head_body = re.sub(
                r'style="([^"]+)"',
                lambda m: 'style="' + re.sub(r'\s*([:;])\s*', r'\1', re.sub(r'\s+', ' ', m.group(1).strip())).rstrip(';') + '"',
                html_head_body,
            )
            content = html_head_body + content[script_idx:]
    # Minify CSS inside style tags
    def replace_style(match):
        attrs = match.group(1)
        css = match.group(2)
        css = re.sub(r'/\*[\s\S]*?\*/', '', css)
        css = re.sub(r'\s+', ' ', css)
        css = re.sub(r'\s*([\{\};:,>+~])\s*', r'\1', css)
        return f'<style{attrs}>{css.strip()}</style>'
    content = re.sub(r'<style([^>]*)>([\s\S]*?)</style>', replace_style, content)
    # Strip standalone full-line // comments and leading line indentation
    content = re.sub(r'(?m)^[ \t]*//[^\n]*\n', '', content)
    content = re.sub(r'(?m)^[ \t]+', '', content)
    content = re.sub(r'\n{2,}', '\n', content)
    content = re.sub(
        r'<script([^>]*)>([\s\S]*?)</script>',
        lambda m: f'<script{m.group(1)}>{_minify_js_tokens_safe(m.group(2))}</script>',
        content,
    )
    content = re.sub(r'(?<!</script>)\s*\n\s*(?=<(?!/script))', '', content)
    return content

# Compile-Time Dynamic Engine Catalog & Theme Extraction
script_dir = os.path.dirname(os.path.abspath(__file__)) if '__file__' in globals() else os.path.abspath("scripts")
sys.path.insert(0, script_dir)
from extract_engine_catalog import extract_engine_catalog, extract_themes

engine_catalog = extract_engine_catalog(os.path.join(repo_dir, "src", "engines"))
themes = extract_themes(os.path.join(repo_dir, "src", "api", "WebServerAPI.cpp"))

catalog_json = json.dumps(engine_catalog, separators=(',', ':'))
themes_json = json.dumps(themes, separators=(',', ':'))

injections = (
    f"window.COMPILED_ENGINE_CATALOG = {catalog_json};\n"
    f"window.COMPILED_THEMES = {themes_json};\n"
    "window.ENGINE_META_MAP = Object.fromEntries(window.COMPILED_ENGINE_CATALOG.map(e => [e.metadata.id, { name: e.metadata.name, category: e.metadata.category, version: e.metadata.version }]));"
)

if "/* [[COMPILED_ENGINE_CATALOG]] */" in html_text:
    html_text = html_text.replace("/* [[COMPILED_ENGINE_CATALOG]] */", injections)
    print(f"✅ Injected compile-time engine catalog ({len(engine_catalog)} engines), {len(themes)} themes, and metadata into WebUI.")

minified_html = minify_webui(html_text)
try:
    for idx, part in enumerate(minified_html.split("<script>")[1:], 1):
        script_code = part.split("</script>")[0]
        res = subprocess.run(["node", "--check", "-"], input=script_code, text=True, capture_output=True)
        if res.returncode != 0:
            print(f"❌ Minified JavaScript SyntaxError (block {idx}):\n{res.stderr}")
            sys.exit(1)
except FileNotFoundError:
    pass
raw_data = minified_html.encode('utf-8')

# Gzip compress WebUI HTML to save ~190KB flash and prevent LwIP TCP buffer exhaustion
data = gzip.compress(raw_data, compresslevel=9)

# Content-based ETag: derived from the *payload*, not from the git commit. A commit-derived tag
# never changes when data/index.html is edited without committing, so browsers kept serving a
# stale cached UI during development.
etag = hashlib.sha256(raw_data).hexdigest()[:16]

out = []
out.append(f"// Auto-generated by scripts/build_webui.py")
out.append(f"// Compressed Size: {len(data)} bytes (minified uncompressed: {len(raw_data)} bytes)")
out.append(f"const size_t WebUI_html_len = {len(data)};")
out.append(f'const char WebUI_html_etag[] = "{etag}";')
out.append("const uint8_t WebUI_html[] PROGMEM = {")

# Format bytes into hex array (12 bytes per line)
bytes_strs = [f"0x{b:02x}" for b in data]
for i in range(0, len(bytes_strs), 12):
    out.append("  " + ", ".join(bytes_strs[i:i+12]) + ",")

out.append("};")

webui_content = "\n".join(out) + "\n"
if not os.path.exists(output_file) or open(output_file, "r", encoding="utf-8").read() != webui_content:
    with open(output_file, "w", encoding="utf-8") as f:
        f.write(webui_content)
    print(f"Successfully generated {output_file} ({len(data)} bytes gzipped, saved {len(raw_data) - len(data)} bytes).")
else:
    print(f"WebUI {output_file} is up-to-date ({len(data)} bytes gzipped).")

# Determine Firmware Version dynamically from CI/CD Tag -> Git Tag -> VERSION file
firmware_version = ""

# 1. Check CI/CD environment variable (e.g. GITHUB_REF_NAME when pushed with tag v3.0.1)
ref_name = os.environ.get("GITHUB_REF_NAME", "")
if ref_name.startswith("v") and re.match(r"^v\d+\.\d+", ref_name):
    firmware_version = ref_name.lstrip("v")

# 2. Dynamic Git Tag detection via git describe
if not firmware_version:
    try:
        tag_desc = subprocess.check_output(['git', 'describe', '--tags', '--always'], cwd=repo_dir).decode('ascii').strip()
        m = re.match(r"^v?(\d+\.\d+\.\d+(?:-(?!\d+-g[0-9a-f]+$)[0-9A-Za-z.]+)?)(?:-(\d+)-g[0-9a-f]+)?$", tag_desc)
        if m:
            firmware_version = m.group(1)
            if m.group(2) and m.group(2) != "0":
                firmware_version = f"{firmware_version}-dev"
        elif tag_desc:
            firmware_version = tag_desc.lstrip("v")
    except Exception:
        pass

# 3. Read base version from VERSION file if present
if not firmware_version:
    version_file = os.path.join(repo_dir, "VERSION")
    if os.path.exists(version_file):
        with open(version_file, "r") as vf:
            firmware_version = vf.read().strip().lstrip("v")

# 4. Fallback if still empty
if not firmware_version:
    firmware_version = "0.0.0"

# Generate Git commit hash
try:
    git_commit = subprocess.check_output(['git', 'rev-parse', '--short', 'HEAD'], cwd=repo_dir).decode('ascii').strip()
except Exception:
    git_commit = "unknown"

# Use deterministic commit timestamp if in git repository, fallback to current UTC time
build_timestamp = ""
try:
    build_timestamp = subprocess.check_output(
        ['git', 'log', '-1', '--format=%cd', '--date=format:%Y-%m-%d %H:%M:%S UTC'],
        cwd=repo_dir,
        stderr=subprocess.DEVNULL
    ).decode('ascii').strip()
except Exception:
    pass

if not build_timestamp:
    build_timestamp = time.strftime("%Y-%m-%d %H:%M:%S UTC", time.gmtime())

build_info_content = (f'#pragma once\n'
                      f'#ifndef FIRMWARE_VERSION\n#define FIRMWARE_VERSION "{firmware_version}"\n#endif\n'
                      f'#ifndef BUILD_GIT_COMMIT\n#define BUILD_GIT_COMMIT "{git_commit}"\n#endif\n'
                      f'#ifndef BUILD_TIMESTAMP\n#define BUILD_TIMESTAMP "{build_timestamp}"\n#endif\n')

build_info_file = os.path.join(repo_dir, "src", "core", "BuildInfo.h")
if not os.path.exists(build_info_file) or open(build_info_file, "r", encoding="utf-8").read() != build_info_content:
    with open(build_info_file, "w", encoding="utf-8") as f:
        f.write(build_info_content)
    print(f"Successfully generated {build_info_file} (v{firmware_version}, commit {git_commit}).")
else:
    print(f"{build_info_file} is up-to-date (v{firmware_version}, commit {git_commit}).")

try:
    Import("env")
    env.Append(CPPDEFINES=[("BUILD_GIT_COMMIT", f'\\"{git_commit}\\"')])
    if env.get("PIOENV") in ("esp32dev", "esp32dev_memtrace"):
        env.Append(CXXFLAGS=["-fno-exceptions"])

    def verify_app0_partition_fit(source, target, env):
        import struct

        fw_path = str(target[0])
        build_dir = os.path.dirname(fw_path)
        part_path = os.path.join(build_dir, "partitions.bin")
        if not os.path.exists(fw_path) or not os.path.exists(part_path):
            return
        fw_size = os.path.getsize(fw_path)
        raw = open(part_path, "rb").read()
        app0_size = None
        for off in range(0, len(raw) - 31, 32):
            magic, ptype, sub, addr, size = struct.unpack("<HBBII", raw[off : off + 12])
            if magic != 0x50AA:
                break
            if ptype == 0x00 and sub in (0x00, 0x10):
                app0_size = size
                break
        if app0_size is not None:
            safety_margin = 16384
            pct = (fw_size * 100.0) / float(app0_size)
            print(
                f"🔍 [Partition Gate] firmware.bin = {fw_size} B / app0 = {app0_size} B ({pct:.1f}%, headroom = {app0_size - fw_size} B)"
            )
            if fw_size > app0_size - safety_margin:
                print(
                    f"❌ FATAL ERROR: firmware.bin ({fw_size} B) exceeds app0 partition safety limit "
                    f"({app0_size - safety_margin} B, partition={app0_size} B)! ESP32 bootloader will SW_RESET bootloop."
                )
                sys.exit(1)

    env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", verify_app0_partition_fit)
except Exception:
    pass

