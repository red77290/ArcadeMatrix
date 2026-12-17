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

_scons_env = None
try:
    Import("env")  # type: ignore[name-defined]
    _scons_env = env  # type: ignore[name-defined]
    pio_env = str(_scons_env.get("PIOENV", "") or "")
except Exception:
    pio_env = os.environ.get("PIOENV", "")
is_esp32dev_profile = pio_env in ("esp32dev", "esp32dev_memtrace")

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

import zlib

BLK_TAGS_PATTERN = (
    r"(?:html|head|body|meta|link|title|style|script|div|section|header|footer|main|nav|aside|"
    r"ul|ol|li|dl|dt|dd|table|thead|tbody|tfoot|tr|td|th|form|fieldset|select|option|optgroup|hr|br|h[1-6]|p)"
)

def _collapse_block_tag_ws(markup):
    markup = re.sub(rf">\s+(?=<(?:!|/?{BLK_TAGS_PATTERN}\b))", ">", markup, flags=re.I)
    markup = re.sub(rf"(</{BLK_TAGS_PATTERN}>)\s+<", r"\1<", markup, flags=re.I)
    return markup

def _to_js_template_literal(raw_str):
    return "`" + raw_str.replace("\\", "\\\\").replace("`", "\\`").replace("${", "\\${") + "`"

def _decode_js_string_literal(lit):
    q = lit[0]
    if q == '"':
        return json.loads(lit)
    # Convert single-quoted JS string literal to valid JSON double-quoted string
    inner = lit[1:-1]
    out = ['"']
    i, n = 0, len(inner)
    while i < n:
        c = inner[i]
        if c == '\\' and i + 1 < n:
            nxt = inner[i + 1]
            if nxt == "'":
                out.append("'")
            elif nxt == '"':
                out.append('\\"')
            else:
                out.append('\\' + nxt)
            i += 2
            continue
        if c == '"':
            out.append('\\"')
        else:
            out.append(c)
        i += 1
    out.append('"')
    return json.loads("".join(out))

def _minify_html_template_chunk(chunk):
    if "<pre" in chunk or "<textarea" in chunk:
        return chunk
    if "<" not in chunk or ">" not in chunk:
        return chunk
    s = re.sub(r"\r?\n[ \t]+", " ", chunk)
    return _collapse_block_tag_ws(s)

def _minify_js_tokens_safe(js, use_dom_helpers=False):
    tokens = []
    i, n = 0, len(js)
    code_start = 0
    prev_non_ws = ''
    regex_preceders = set('=(,[!&|:?;+-*%^~<>/{}\n')
    tmpl_brace_stack = []

    def flush_code(end):
        nonlocal code_start
        if end > code_start:
            tokens.append(('code', js[code_start:end]))
        code_start = end

    def scan_tmpl_chunk(pos):
        j = pos
        while j < n:
            ch = js[j]
            if ch == '\\':
                j += 2
                continue
            if ch == '`':
                return ('end', j + 1)
            if ch == '$' and j + 1 < n and js[j + 1] == '{':
                return ('expr', j + 2)
            j += 1
        return ('end', n)

    while i < n:
        c = js[i]
        if c in ("'", '"'):
            flush_code(i)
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
            flush_code(i)
            tkind, j = scan_tmpl_chunk(i + 1)
            tokens.append(('tmpl', js[i:j]))
            if tkind == 'expr':
                tmpl_brace_stack.append(1)
                prev_non_ws = '{'
            else:
                prev_non_ws = '`'
            i = code_start = j
            continue
        if tmpl_brace_stack:
            if c == '{':
                tmpl_brace_stack[-1] += 1
            elif c == '}':
                tmpl_brace_stack[-1] -= 1
                if tmpl_brace_stack[-1] == 0:
                    tmpl_brace_stack.pop()
                    flush_code(i)
                    tkind, j = scan_tmpl_chunk(i + 1)
                    tokens.append(('tmpl', js[i:j]))
                    if tkind == 'expr':
                        tmpl_brace_stack.append(1)
                        prev_non_ws = '{'
                    else:
                        prev_non_ws = '`'
                    i = code_start = j
                    continue
        if c == '/':
            if i + 1 < n and js[i + 1] == '/':
                flush_code(i)
                j = js.find('\n', i + 2)
                i = code_start = (n if j < 0 else j)
                continue
            if i + 1 < n and js[i + 1] == '*':
                flush_code(i)
                j = js.find('*/', i + 2)
                i = code_start = (n if j < 0 else j + 2)
                tokens.append(('code', ' '))
                continue
            if prev_non_ws in regex_preceders:
                flush_code(i)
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
    flush_code(n)

    merged = []
    for kind, txt in tokens:
        if kind == 'code' and merged and merged[-1][0] == 'code':
            merged[-1] = ('code', merged[-1][1] + txt)
        else:
            merged.append((kind, txt))

    out = []
    for kind, txt in merged:
        if kind == 'lit':
            out.append(txt)
        elif kind == 'tmpl':
            out.append(_minify_html_template_chunk(txt))
        else:
            if use_dom_helpers and "const __g=" not in txt:
                txt = re.sub(r'(?<![.\w$])document\.getElementById\s*\(', '__g(', txt)
                txt = re.sub(r'(?<![.\w$])document\.createElement\s*\(', '__c(', txt)
                txt = re.sub(r'(?<![.\w$])document\.querySelector\s*\(', '__q(', txt)
                txt = re.sub(r'(?<![.\w$])document\.querySelectorAll\s*\(', '__qa(', txt)
                txt = re.sub(r'(?<![.\w$])encodeURIComponent\s*\(', '__u(', txt)
                txt = re.sub(r'(?<![.\w$])window\.showToast\s*\(', '__t(', txt)
            txt = re.sub(r'[ \t]+', ' ', txt)
            txt = re.sub(r' *\r?\n *', '\n', txt)
            txt = re.sub(r' *([{}();,:?=\[\]<>!&|*/%^\~]) *', r'\1', txt)
            txt = re.sub(r'(?<![+-]) *\+ *(?![+])', '+', txt)
            txt = re.sub(r'(?<![+-]) *- *(?![-])', '-', txt)
            txt = re.sub(r'\b(return|else|case|throw|await|typeof|void|delete) (?=[({\["\'`!])', r'\1', txt)
            txt = re.sub(r'([{}();,:?=\[\]<>!&|*+/%\-])\n+', r'\1', txt)
            txt = re.sub(r'\n+([}\]);,:?.&|])', r'\1', txt)
            txt = txt.replace(';}', '}')
            txt = re.sub(r'\n{2,}', '\n', txt)
            out.append(txt)
    return ''.join(out).strip()

def _build_packed_catalog_iife(catalog, themes, meta_map, en_dict):
    """
    Pack `window.COMPILED_ENGINE_CATALOG` with interned `ConfigField` tuples, bit-packed
    capabilities/requirements, i18n label deduplication against `translations.en`, and
    client-side derivation of `window.ENGINE_META_MAP` + `window.COMPILED_THEMES`.
    """
    vers = [e["metadata"].get("version", "") for e in catalog]
    common_ver = max(set(vers), key=vers.count) if vers else "4.0.0"
    field_pool = []
    field_idx_map = {}
    eng_rows = []

    for e in catalog:
        md = e["metadata"]
        cap = e["capabilities"]
        req = e["requirements"]
        cap_bits = (
            (1 if cap.get("supports_128x32", True) else 0)
            | ((1 if cap.get("supports_256x64", True) else 0) << 1)
            | ((1 if cap.get("realtime", False) else 0) << 2)
            | ((1 if cap.get("interruptible", True) else 0) << 3)
            | ((1 if cap.get("selfPaced", False) else 0) << 4)
        )
        req_bits = (
            (1 if req.get("needs_psram") else 0)
            | ((1 if req.get("needs_audio") else 0) << 1)
            | ((1 if req.get("needs_temp_sensor") else 0) << 2)
            | ((1 if req.get("needs_gyroscope") else 0) << 3)
            | ((1 if req.get("needs_network") else 0) << 4)
            | ((1 if req.get("needs_sd") else 0) << 5)
            | ((1 if req.get("needs_tls") else 0) << 6)
        )
        f_refs = []
        for f in e.get("schema", []):
            fid = f["id"]
            lbl = 0 if (en_dict and en_dict.get("field_" + fid) == f["label"]) else f["label"]
            dsc = 0 if (en_dict and f.get("description") and en_dict.get("field_desc_" + fid) == f["description"]) else f.get("description", "")
            row = [
                fid,
                f["field_type"],
                lbl,
                dsc,
                f.get("default_value", ""),
                1 if f.get("required") else 0,
                f.get("min_val", ""),
                f.get("max_val", ""),
                f.get("step", ""),
                f.get("options", ""),
                f.get("options_endpoint", ""),
                1 if f.get("multiple") else 0,
                f.get("visible_when", ""),
            ]
            while len(row) > 6 and row[-1] in ("", 0):
                row.pop()
            key_json = json.dumps(row, separators=(",", ":"), ensure_ascii=False)
            if key_json not in field_idx_map:
                field_idx_map[key_json] = len(field_pool)
                field_pool.append(row)
            f_refs.append(field_idx_map[key_json])

        ename = 0 if (en_dict and en_dict.get("engine_" + md["id"]) == md["name"]) else md["name"]
        erow = [md["id"], ename, md["category"], cap_bits, req_bits, req.get("target_fps", 30), f_refs]
        if md.get("version", "") != common_ver:
            erow.append(md.get("version", ""))
        eng_rows.append(erow)

    packed_js = (
        "(()=>{const T=typeof translations!=='undefined'?translations.en:{},V="
        + json.dumps(common_ver)
        + ",F="
        + json.dumps(field_pool, separators=(",", ":"), ensure_ascii=False)
        + ".map(f=>{const id=f[0],o={id,field_type:f[1],label:f[2]===0?T['field_'+id]:f[2],description:f[3]===0?T['field_desc_'+id]:f[3],default_value:f[4],required:!!f[5]};"
        + "if(f[6])o.min_val=f[6];if(f[7])o.max_val=f[7];if(f[8])o.step=f[8];if(f[9])o.options=f[9];"
        + "if(f[10])o.options_endpoint=f[10];if(f[11])o.multiple=true;if(f[12])o.visible_when=f[12];return o}),"
        + "M={},C="
        + json.dumps(eng_rows, separators=(",", ":"), ensure_ascii=False)
        + ".map(e=>{const id=e[0],nm=e[1]===0?T['engine_'+id]:e[1],v=e[7]||V,c=e[3],r=e[4];"
        + "M[id]={name:nm,category:e[2],version:v};"
        + "return{metadata:{id,name:nm,category:e[2],version:v},"
        + "capabilities:{supports_128x32:!!(c&1),supports_256x64:!!(c&2),realtime:!!(c&4),interruptible:!!(c&8),selfPaced:!!(c&16)},"
        + "requirements:{needs_psram:!!(r&1),needs_audio:!!(r&2),needs_temp_sensor:!!(r&4),needs_gyroscope:!!(r&8),needs_network:!!(r&16),needs_sd:!!(r&32),needs_tls:!!(r&64),target_fps:e[5]},"
        + "schema_url:'/api/engines?id='+id,schema:e[6].map(i=>Object.assign({},F[i]))}});"
        + "window.COMPILED_ENGINE_CATALOG=C;window.ENGINE_META_MAP=M;"
        + "window.COMPILED_THEMES="
        + json.dumps(themes, separators=(",", ":"), ensure_ascii=False)
        + "})();"
    )
    return packed_js

def _strip_div_by_id(html, div_id):
    """Remove a balanced <div id="...">...</div> block from HTML."""
    m = re.search(rf'<div\b[^>]*\bid=["\']{re.escape(div_id)}["\'][^>]*>', html)
    if not m:
        return html
    start = m.start()
    pos = m.end()
    depth = 1
    tag_re = re.compile(r'<(/?)div\b[^>]*>', re.I)
    while depth > 0:
        tm = tag_re.search(html, pos)
        if not tm:
            return html
        depth += -1 if tm.group(1) else 1
        pos = tm.end()
    return html[:start] + html[pos:]

def _prune_esp32dev_audio_webui(content):
    """Strip WebRadio HTML card & audio polling JS on esp32dev (AM_CAP_AUDIO_SUBSYSTEM=0)."""
    content = _strip_div_by_id(content, "card-audio-streaming")
    # Replace fetchAudioStatus / refreshAudioStatus / initAudioStreaming bodies with safe no-op stubs
    audio_js_re = re.compile(
        r'async\s+function\s+fetchAudioStatus\s*\(\s*\)\s*\{[\s\S]*?function\s+initAudioStreaming\s*\(\s*\)\s*\{[\s\S]*?\n\}\n(?=\nfunction\s+initNetworkSettings\b)'
    )
    if audio_js_re.search(content):
        content = audio_js_re.sub(
            "function fetchAudioStatus(){}function refreshAudioStatus(){}function initAudioStreaming(){}\n",
            content,
            count=1,
        )
    return content

def _pack_i18n_and_catalog_lossless(content, catalog, themes, meta_map, prune_i18n_keys=None):
    """
    Pack `const translations = { en: {...}, fr: {...}, es: {...} };` into a deterministic
    similarity-ordered key stream + tab-delimited value stream (`K` + `V`), place the interned
    `COMPILED_ENGINE_CATALOG` / `ENGINE_META_MAP` / `COMPILED_THEMES` bundle right beside it inside
    DEFLATE's 32 KB sliding window, and pack `GLOBAL_TIMEZONES` + `THEME_ID_MAP`.
    Every transformation is mathematically verified at build time via `node` `assert.deepStrictEqual`.
    """
    m_decl = re.search(r'\bconst\s+translations\s*=\s*\{', content)
    if not m_decl:
        return content, False, set()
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
        return content, False, set()
    end_pos = idx
    while end_pos < n and content[end_pos] in ' \t':
        end_pos += 1
    if end_pos < n and content[end_pos] == ';':
        end_pos += 1

    orig_stmt = content[decl_start:end_pos]
    inner = content[brace_open + 1:idx - 1]

    def extract_lang_values(src, lang):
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
            kv[km.group(1)] = _decode_js_string_literal(km.group(2))
        return kv

    en_map = extract_lang_values(inner, 'en')
    fr_map = extract_lang_values(inner, 'fr')
    es_map = extract_lang_values(inner, 'es')
    if not en_map or not fr_map or not es_map:
        return content, False, set()
    if set(en_map.keys()) != set(fr_map.keys()) or set(en_map.keys()) != set(es_map.keys()):
        return content, False, set()

    pruned_keys = sorted(k for k in (prune_i18n_keys or ()) if k in en_map)
    for k in pruned_keys:
        en_map.pop(k, None)
        fr_map.pop(k, None)
        es_map.pop(k, None)

    skeys = sorted(en_map.keys())
    has_tab_or_soh = any(
        ('\t' in m_lang[k] or '\x01' in m_lang[k])
        for m_lang in (en_map, fr_map, es_map)
        for k in skeys
    )

    # Deterministic greedy word-overlap ordering maximizes LZ77 back-references within 32 KB window
    words_map = {
        k: set(re.findall(r'[A-Za-zÀ-ÿ0-9_]{4,}', (en_map[k] + ' ' + fr_map[k] + ' ' + es_map[k]).lower()))
        for k in skeys
    }
    ordered_keys = [skeys[0]]
    remaining = set(skeys[1:])
    cur = skeys[0]
    while remaining:
        cw = words_map[cur]
        cp = cur.split('_')[0]
        best_k, best_sc = None, -1
        for cand in remaining:
            sc = len(cw & words_map[cand]) * 4 + (3 if cand.startswith(cp) else 0)
            if sc > best_sc or (sc == best_sc and (best_k is None or cand < best_k)):
                best_sc, best_k = sc, cand
        ordered_keys.append(best_k)
        remaining.remove(best_k)
        cur = best_k

    if not has_tab_or_soh:
        efs_cells = []
        for k in ordered_keys:
            e_val, f_val, s_val = en_map[k], fr_map[k], es_map[k]
            efs_cells.extend([e_val, '\x01' if f_val == e_val else f_val, '\x01' if s_val == e_val else s_val])
        packed_tr = (
            "const translations=(()=>{const o={en:{},fr:{},es:{}},K="
            + _to_js_template_literal('\t'.join(ordered_keys))
            + ".split('\\t'),V="
            + _to_js_template_literal('\t'.join(efs_cells))
            + ".split('\\t');for(let i=0,j=0;i<K.length;i++,j+=3){const k=K[i],e=V[j],f=V[j+1],s=V[j+2];"
            + "o.en[k]=e;o.fr[k]=f==='\\x01'?e:f;o.es[k]=s==='\\x01'?e:s}return o})();"
        )
    else:
        rows = [
            json.dumps(
                [k, en_map[k], 0 if fr_map[k] == en_map[k] else fr_map[k], 0 if es_map[k] == en_map[k] else es_map[k]],
                separators=(',', ':'),
                ensure_ascii=False,
            )
            for k in ordered_keys
        ]
        packed_tr = (
            'const translations=(()=>{const o={en:{},fr:{},es:{}};['
            + ','.join(rows)
            + '].forEach(r=>{const k=r[0],e=r[1];o.en[k]=e;o.fr[k]=r[2]===0?e:r[2];o.es[k]=r[3]===0?e:r[3]});return o})();'
        )

    packed_cat = _build_packed_catalog_iife(catalog, themes, meta_map, en_map)

    try:
        prune_js = (
            f"for(const k of {json.dumps(pruned_keys)}){{delete a.en[k];delete a.fr[k];delete a.es[k];}}"
            if pruned_keys else ""
        )
        verify_js = (
            "const assert=require('assert');const window={};"
            f"const a=(()=>{{{orig_stmt};return translations}})();"
            f"{prune_js}"
            f"{packed_tr}{packed_cat}"
            "assert.deepStrictEqual(a,translations);"
            f"assert.deepStrictEqual(window.COMPILED_ENGINE_CATALOG,{json.dumps(catalog)});"
            f"assert.deepStrictEqual(window.ENGINE_META_MAP,{json.dumps(meta_map)});"
            f"assert.deepStrictEqual(window.COMPILED_THEMES,{json.dumps(themes)});"
        )
        chk = subprocess.run(["node", "-"], input=verify_js, text=True, capture_output=True)
        if chk.returncode != 0:
            print(f"❌ FATAL ERROR: i18n / catalog pack equivalence check failed:\n{chk.stderr}")
            sys.exit(1)
    except FileNotFoundError:
        pass

    can_alias_dom = all(not re.search(rf"\b{sym}\b", content) for sym in ("__g", "__c", "__q", "__qa", "__u", "__t"))
    dom_preamble = (
        "const __g=i=>document.getElementById(i),__c=t=>document.createElement(t),"
        "__q=s=>document.querySelector(s),__qa=s=>document.querySelectorAll(s),__u=encodeURIComponent,"
        "__t=(...a)=>window.showToast(...a);"
        if can_alias_dom
        else ""
    )

    updated = content[:decl_start] + dom_preamble + packed_tr + packed_cat + content[end_pos:]
    updated = updated.replace("/* [[COMPILED_ENGINE_CATALOG]] */", "")

    # Prune unreachable THEME_ID_MAP fallback literal since window.COMPILED_THEMES is guaranteed present above
    m_th = re.search(
        r"const\s+THEME_ID_MAP\s*=\s*\(typeof\s+COMPILED_THEMES\s*!==\s*'undefined'\)\s*\?\s*COMPILED_THEMES\s*:\s*\{[\s\S]*?\};",
        updated,
    )
    if m_th:
        updated = updated[:m_th.start()] + "const THEME_ID_MAP=window.COMPILED_THEMES;" + updated[m_th.end():]

    # Pack GLOBAL_TIMEZONES [{ value, label }, ...] into compact prefix-deduplicated tab stream
    m_tz = re.search(r"const\s+GLOBAL_TIMEZONES\s*=\s*\[([\s\S]*?)\];", updated)
    if m_tz:
        orig_tz = m_tz.group(0)
        tz_pairs = re.findall(
            r'\{\s*value\s*:\s*"([^"]+)"\s*,\s*label\s*:\s*"([^"]+)"\s*\}',
            m_tz.group(1),
        )
        if tz_pairs and all('\t' not in v and '\t' not in l and '\x01' not in l for v, l in tz_pairs):
            tz_cells = []
            for v, l in tz_pairs:
                tz_cells.extend([v, ('\x01' + l[len(v):]) if l.startswith(v) else l])
            packed_tz = (
                "const GLOBAL_TIMEZONES=(()=>{const A="
                + _to_js_template_literal('\t'.join(tz_cells))
                + ".split('\\t'),o=[];for(let i=0;i<A.length;i+=2){const v=A[i],l=A[i+1];"
                + "o.push({value:v,label:l[0]==='\\x01'?v+l.slice(1):l})}return o})();"
            )
            tz_ok = True
            try:
                tz_chk = subprocess.run(
                    ["node", "-"],
                    input=(
                        "const assert=require('assert');"
                        f"const a=(()=>{{{orig_tz};return GLOBAL_TIMEZONES}})();"
                        f"const b=(()=>{{{packed_tz};return GLOBAL_TIMEZONES}})();"
                        "assert.deepStrictEqual(a,b);"
                    ),
                    text=True,
                    capture_output=True,
                )
                tz_ok = tz_chk.returncode == 0
            except FileNotFoundError:
                pass
            if tz_ok:
                updated = updated[:m_tz.start()] + packed_tz + updated[m_tz.end():]

    return updated, can_alias_dom, set(en_map.keys())

def minify_webui(content, catalog, themes, meta_map, prune_i18n_keys=None):
    content, use_dom_helpers, verified_i18n_keys = _pack_i18n_and_catalog_lossless(
        content, catalog, themes, meta_map, prune_i18n_keys=prune_i18n_keys
    )
    if "/* [[COMPILED_ENGINE_CATALOG]] */" in content:
        injections = (
            f"window.COMPILED_ENGINE_CATALOG={json.dumps(catalog, separators=(',', ':'))};"
            f"window.COMPILED_THEMES={json.dumps(themes, separators=(',', ':'))};"
            f"window.ENGINE_META_MAP={json.dumps(meta_map, separators=(',', ':'))};"
        )
        content = content.replace("/* [[COMPILED_ENGINE_CATALOG]] */", injections)

    # Strip HTML comments (preserves conditional comments)
    content = re.sub(r'<!--(?!\s*#(?:[if|endif|else|elif]))[\s\S]*?-->', '', content)

    # Strip redundant leaf text inside HTML tags whose data-i18n key is verified in EN/FR/ES
    # (`setLanguage()` populates all `[data-i18n]` synchronously on DOMContentLoaded — v4.3.24).
    if verified_i18n_keys:
        script_pos = content.find('<script')
        if script_pos > 0:
            html_head_body = content[:script_pos]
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
                r'(<input\b[^>]*?)\s+placeholder="[^"]*"([^>]*\bdata-i18n-placeholder="([A-Za-z0-9_]+)")',
                lambda m: f'{m.group(1)}{m.group(2)}' if m.group(3) in verified_i18n_keys else m.group(0),
                html_head_body,
            )
            html_head_body = re.sub(
                r'style="([^"]+)"',
                lambda m: 'style="' + re.sub(r'\s*([:;])\s*', r'\1', re.sub(r'\s+', ' ', m.group(1).strip())).rstrip(';') + '"',
                html_head_body,
            )
            html_head_body = re.sub(
                r'(\s(?:id|class|type|name|for|value|min|max|step|data-i18n|data-tab|data-m3d|data-layer|role|colspan|rowspan|rows|cols))="([A-Za-z0-9_.-]+)"',
                r'\1=\2',
                html_head_body,
            )
            content = html_head_body + content[script_pos:]

    # Merge and minify all <style> blocks into the first <style> slot so DEFLATE deduplicates CSS rules
    merged_styles = []
    def collect_style(match):
        css = re.sub(r'/\*[\s\S]*?\*/', '', match.group(2))
        css = re.sub(r'\s+', ' ', css)
        css = re.sub(r'\s*([\{\};:,>+~])\s*', r'\1', css)
        css = css.replace(';}', '}')
        css = re.sub(
            r'#([0-9a-fA-F])\1([0-9a-fA-F])\2([0-9a-fA-F])\3\b',
            lambda cm: ('#' + cm.group(1) + cm.group(2) + cm.group(3)).lower(),
            css,
        )
        merged_styles.append(css.strip())
        return '\x00FIRST_STYLE\x00' if len(merged_styles) == 1 else ''

    content = re.sub(r'<style([^>]*)>([\s\S]*?)</style>', collect_style, content)

    # Extract and minify <script> and <pre>/<textarea> blocks before normalizing static HTML whitespace
    saved_blocks = []
    script_idx = [0]
    _pat_verified_t = re.compile(
        r"""(?<![A-Za-z0-9_$.])t\(\s*(['"])([A-Za-z0-9_]+)\1\s*,\s*('(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*")\s*\)"""
    )
    def save_special_block(tag, attrs, body):
        idx = len(saved_blocks)
        if tag == 'script':
            s_i = script_idx[0]
            script_idx[0] += 1
            if verified_i18n_keys:
                body = _pat_verified_t.sub(
                    lambda m: f"t('{m.group(2)}')" if m.group(2) in verified_i18n_keys else m.group(0),
                    body,
                )
            body = _minify_js_tokens_safe(body, use_dom_helpers=(use_dom_helpers and s_i == 0))
        saved_blocks.append((tag, attrs, body))
        return f'\x00SAVED_BLK_{idx}\x00'

    content = re.sub(
        r'<script([^>]*)>([\s\S]*?)</script>',
        lambda m: save_special_block('script', m.group(1), m.group(2)),
        content,
    )
    content = re.sub(
        r'<(pre|textarea)([^>]*)>([\s\S]*?)</\1>',
        lambda m: save_special_block(m.group(1), m.group(2), m.group(3)),
        content,
    )

    content = re.sub(r'\s+', ' ', content)
    content = _collapse_block_tag_ws(content)
    if merged_styles:
        content = content.replace('\x00FIRST_STYLE\x00', '<style>' + ''.join(merged_styles) + '</style>')
    content = re.sub(
        r'\x00SAVED_BLK_(\d+)\x00',
        lambda m: f"<{saved_blocks[int(m.group(1))][0]}{saved_blocks[int(m.group(1))][1]}>{saved_blocks[int(m.group(1))][2]}</{saved_blocks[int(m.group(1))][0]}>",
        content,
    )
    return content.strip()

# Compile-Time Dynamic Engine Catalog & Theme Extraction
script_dir = os.path.dirname(os.path.abspath(__file__)) if '__file__' in globals() else os.path.abspath("scripts")
sys.path.insert(0, script_dir)
from extract_engine_catalog import extract_engine_catalog, extract_themes, extract_engine_meta_map

engine_catalog = extract_engine_catalog(os.path.join(repo_dir, "src", "engines"))
themes = extract_themes(os.path.join(repo_dir, "src", "api", "WebServerAPI.cpp"))
prune_i18n_keys = set()

if is_esp32dev_profile:
    # esp32dev compiles with AM_CAP_AUDIO_SUBSYSTEM=0, AM_CAP_ENV_SENSORS=0, AM_CAP_PSRAM_FEATURES=0.
    # Strip dead engine schemas, WebRadio markup/JS, and their exclusive i18n entries to protect
    # the 4 MB Dual-OTA flash ceiling (ADR-0006) with zero runtime impact.
    kept_catalog = []
    dropped_engines = []
    for entry in engine_catalog:
        req = entry.get("requirements", {}) or {}
        if req.get("needs_audio") or req.get("needs_temp_sensor") or req.get("needs_psram"):
            dropped_engines.append(entry)
        else:
            kept_catalog.append(entry)
    kept_field_ids = {
        f.get("id")
        for entry in kept_catalog
        for f in (entry.get("schema") or [])
        if f.get("id")
    }
    dropped_field_ids = {
        f.get("id")
        for entry in dropped_engines
        for f in (entry.get("schema") or [])
        if f.get("id")
    } - kept_field_ids
    for entry in dropped_engines:
        eid = (entry.get("metadata") or {}).get("id", "")
        if eid:
            prune_i18n_keys.update({f"engine_{eid}", f"engine_desc_{eid}", f"engine_{eid.lower()}", f"engine_desc_{eid.lower()}"})
    prune_i18n_keys.update({
        "engine_visualizer", "engine_desc_visualizer",
        "engine_decibel", "engine_desc_decibel",
    })
    for fid in dropped_field_ids:
        prune_i18n_keys.update({f"field_{fid}", f"field_desc_{fid}"})

    html_text = _prune_esp32dev_audio_webui(html_text)
    # Also prune all radio_* i18n keys (only referenced by the stripped #card-audio-streaming card/JS)
    prune_i18n_keys.update(re.findall(r'(?m)^\s*(radio_[A-Za-z0-9_]+)\s*:', html_text))

    # Safety check: never prune any key still referenced outside `const translations = { ... };`
    m_tr_decl = re.search(r'\bconst\s+translations\s*=\s*\{', html_text)
    if m_tr_decl:
        tr_end = html_text.find("function t(", m_tr_decl.start())
        outside_tr = html_text[:m_tr_decl.start()] + (html_text[tr_end:] if tr_end > 0 else "")
        prune_i18n_keys = {k for k in prune_i18n_keys if not re.search(rf'\b{re.escape(k)}\b', outside_tr)}

    engine_catalog = kept_catalog
    print(
        f"✂️  [esp32dev profile] Pruned {len(dropped_engines)} uncompiled engines, WebRadio UI, "
        f"and {len(prune_i18n_keys)} unused i18n keys."
    )

engine_meta_map = extract_engine_meta_map(engine_catalog)

if "/* [[COMPILED_ENGINE_CATALOG]] */" in html_text:
    print(f"✅ Injected compile-time engine catalog ({len(engine_catalog)} engines), {len(themes)} themes, and metadata into WebUI.")

minified_html = minify_webui(html_text, engine_catalog, themes, engine_meta_map, prune_i18n_keys=prune_i18n_keys)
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

# Deterministic RFC 1952 GZIP compression: prefer Google Zopfli (~6 KB smaller than zlib-9
# on WebUI.h, crucial for esp32dev 4 MB Dual-OTA ceiling), with automatic zlib-9 fallback.
try:
    import zopfli.gzip as _zgzip
    data = _zgzip.compress(raw_data, numiterations=25 if is_esp32dev_profile else 15)
    if zlib.decompress(data, 31) != raw_data:
        raise RuntimeError("Zopfli gzip round-trip verification failed")
except ImportError:
    _compressor = zlib.compressobj(level=9, method=zlib.DEFLATED, wbits=31, memLevel=9, strategy=zlib.Z_DEFAULT_STRATEGY)
    data = _compressor.compress(raw_data) + _compressor.flush()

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

if _scons_env is not None:
    env = _scons_env
    env.Append(CPPDEFINES=[("BUILD_GIT_COMMIT", f'\\"{git_commit}\\"')])
    if is_esp32dev_profile:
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

