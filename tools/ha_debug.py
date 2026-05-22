import json
import os
import sys
import urllib.request
import urllib.error
import codecs

# 保证控制台输出为 UTF-8，避免中文乱码
try:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass

def load_conf():
    candidates = [
        os.path.join(os.getcwd(), "data", "conf.json"),
        os.path.join(os.getcwd(), "conf.json"),
    ]
    for p in candidates:
        if os.path.exists(p):
            with open(p, "r", encoding="utf-8") as f:
                return json.load(f)
    raise FileNotFoundError("conf.json not found")

def http_get(url, headers):
    req = urllib.request.Request(url, headers=headers, method="GET")
    with urllib.request.urlopen(req, timeout=10) as resp:
        data = resp.read()
        return data.decode("utf-8", errors="ignore")

def str_trim(s):
    return s.strip()

def extract_first_int(s):
    n = 0
    has = False
    for c in s:
        if c.isdigit():
            has = True
            n = n * 10 + int(c)
        elif has:
            break
    return n if has else None

def parse_festivals(v):
    items = []
    if isinstance(v, list):
        for f in v:
            days = None
            if isinstance(f, dict):
                if "阳历天数" in f and isinstance(f["阳历天数"], int):
                    days = f["阳历天数"]
                elif "距离天数" in f and isinstance(f["距离天数"], int):
                    days = f["距离天数"]
                elif "阳历天数说明" in f and isinstance(f["阳历天数说明"], str):
                    days = extract_first_int(f["阳历天数说明"])
                elif "距离天数说明" in f and isinstance(f["距离天数说明"], str):
                    days = extract_first_int(f["距离天数说明"])
                name = f.get("名称", "")
                if days is not None and days <= 30 and name:
                    items.append((name, days))
            elif isinstance(f, str):
                seg = f.replace("　", " ").strip()
                dval = extract_first_int(seg)
                if dval is not None and dval <= 30:
                    idx_digit = None
                    for i, ch in enumerate(seg):
                        if ch.isdigit():
                            idx_digit = i
                            break
                    name = str_trim(seg[:idx_digit]) if idx_digit and idx_digit > 0 else ""
                    if name:
                        items.append((name, dval))
    elif isinstance(v, str):
        t = v.replace("　", " ")
        colon = t.find(":")
        if colon < 0:
            colon = t.find("：")
        if colon >= 0:
            t = t[colon + 1 :]
        t = t.replace("，", ",").replace("、", ",")
        start = 0
        while start < len(t):
            comma = t.find(",", start)
            if comma < 0:
                comma = len(t)
            seg = str_trim(t[start:comma])
            if seg:
                dval = extract_first_int(seg)
                if dval is not None and dval <= 30:
                    idx_digit = None
                    for i, ch in enumerate(seg):
                        if ch.isdigit():
                            idx_digit = i
                            break
                    name = str_trim(seg[:idx_digit]) if idx_digit and idx_digit > 0 else ""
                    if name:
                        items.append((name, dval))
            start = comma + 1
    return items

def parse_birthdays(v):
    items = []
    if isinstance(v, list):
        for b in v:
            if isinstance(b, dict):
                days = None
                if "阳历天数" in b and isinstance(b["阳历天数"], int):
                    days = b["阳历天数"]
                elif "阳历天数说明" in b and isinstance(b["阳历天数说明"], str):
                    days = extract_first_int(b["阳历天数说明"])
                name = b.get("名称", "")
                if days is not None and days <= 30 and name:
                    items.append((name, days))
    return items

def main():
    conf = load_conf()
    host = conf.get("ha_host", "")
    port = conf.get("ha_port", 8123)
    token = conf.get("ha_token", "")
    entity = conf.get("ha_lunar_entity", "sensor.lunar_calendar")
    if not host or not token:
        print("配置缺失 ha_host 或 ha_token")
        sys.exit(2)
    url = f"http://{host}:{port}/api/states/{entity}"
    headers = {
        "Authorization": "Bearer " + token,
        "Content-Type": "application/json",
    }
    try:
        payload = http_get(url, headers)
    except urllib.error.HTTPError as e:
        print(f"HTTPError {e.code}")
        sys.exit(3)
    except Exception as e:
        print(f"Error {e}")
        sys.exit(3)
    try:
        data = json.loads(payload)
    except Exception as e:
        print("JSON parse error")
        sys.exit(4)
    attrs = data.get("attributes", {})
    vfest = None
    if "最近的节日" in attrs:
        vfest = attrs["最近的节日"]
    else:
        for k, v in attrs.items():
            if isinstance(v, str) and ("最近的节日" in v):
                vfest = v
                break
    vbirth = attrs.get("生日")
    # 打印可见中文键，验证编码
    print("属性键数量:", len(attrs))
    preview_keys = list(attrs.keys())[:20]
    print("键预览:", preview_keys)
    fest_items = parse_festivals(vfest) if vfest is not None else []
    birth_items = parse_birthdays(vbirth) if vbirth is not None else []
    print("最近的节日原始类型:", type(vfest).__name__ if vfest is not None else "None")
    if isinstance(vfest, str):
        print("最近的节日原始字符串:", vfest)
    if isinstance(vfest, list):
        print("最近的节日列表长度:", len(vfest))
        if len(vfest) > 0:
            print("最近的节日第一个元素类型:", type(vfest[0]).__name__)
            print("最近的节日前五项示例:", vfest[:5])
    print("节日解析结果:", fest_items)
    print("生日解析结果:", birth_items)
    combined = []
    for n, d in birth_items:
        combined.append((n, d, True))
    for n, d in fest_items:
        combined.append((n, d, False))
    combined.sort(key=lambda x: x[1])
    final = []
    bcount = 0
    for item in combined:
        if item[2]:
            final.append(item)
            bcount += 1
            if len(final) >= 2:
                break
    if len(final) < 2:
        for item in combined:
            if not item[2]:
                final.append(item)
                if len(final) >= 2:
                    break
    print("最终显示两项:", [(n, d) for n, d, _ in final])

if __name__ == "__main__":
    main()
