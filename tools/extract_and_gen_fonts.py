
import os
import re
from PIL import Image, ImageFont, ImageDraw
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TTF_PATH = str(ROOT / "assets" / "fonts" / "FZCHAOZYTJW.TTF")
FONT_FILE = str(ROOT / "font_new_cn.c")
LUNAR_JS = str(ROOT / "assets" / "fonts" / "lunar.js")
FONT_SIZE = 16

def get_existing_chars(content):
    existing = set()
    matches = re.findall(r'\{\s*//\s*(.)', content)
    for m in matches:
        existing.add(m)
    return existing

def glyph_to_bitmap(char):
    img = Image.new("1", (FONT_SIZE, FONT_SIZE), 0)
    draw = ImageDraw.Draw(img)
    font = ImageFont.truetype(TTF_PATH, FONT_SIZE)
    draw.text((0, 0), char, fill=1, font=font)
    
    bitmap = []
    for y in range(FONT_SIZE):
        byte_val = 0
        for x in range(16):
            pixel = img.getpixel((x, y))
            if x < 8:
                if pixel:
                    byte_val |= (1 << (7 - x))
                if x == 7:
                    bitmap.append(byte_val)
                    byte_val = 0
            else:
                if pixel:
                    byte_val |= (1 << (7 - (x - 8)))
                if x == 15:
                    bitmap.append(byte_val)
                    byte_val = 0
    return bitmap

def generate_entry(char):
    utf8_bytes = list(char.encode('utf-8'))
    while len(utf8_bytes) < 3:
        utf8_bytes.append(0)
    
    idx_str = ", ".join(f"0x{b:02X}" for b in utf8_bytes)
    bitmap = glyph_to_bitmap(char)
    msk_str = ", ".join(f"0x{b:02X}" for b in bitmap)
    
    entry = f"  {{ // {char}\n"
    entry += f"    {{{idx_str}}},\n"
    entry += f"    {{{msk_str}}}\n"
    entry += "  },"
    return entry

def extract_chars_from_lunar_js():
    with open(LUNAR_JS, 'r', encoding='utf-8') as f:
        content = f.read()
    
    found_chars = set()
    
    # 1. jr.xxx values in I18n
    jr_matches = re.findall(r"'jr\.[^']+'\s*:\s*'([^']+)'", content)
    for m in jr_matches:
        for char in m:
            if '\u4e00' <= char <= '\u9fa5':
                found_chars.add(char)

    # 2. Extract ALL strings containing Chinese characters
    # This covers _f('Name'), OTHER_FESTIVAL arrays, WEEK_FESTIVAL, descriptions, etc.
    # We look for single or double quoted strings
    str_matches = re.findall(r"['\"]([^'\"]*[\u4e00-\u9fa5]+[^'\"]*)['\"]", content)
    for m in str_matches:
        for char in m:
            if '\u4e00' <= char <= '\u9fa5':
                found_chars.add(char)
            
    return found_chars

def main():
    if not os.path.exists(TTF_PATH):
        print(f"Error: {TTF_PATH} not found.")
        return

    if not os.path.exists(FONT_FILE):
        print(f"Error: {FONT_FILE} not found.")
        return

    with open(FONT_FILE, 'r', encoding='utf-8') as f:
        content = f.read()

    existing_chars = get_existing_chars(content)
    print(f"Found {len(existing_chars)} existing characters in {FONT_FILE}.")

    lunar_chars = extract_chars_from_lunar_js()
    print(f"Found {len(lunar_chars)} unique Chinese characters in {LUNAR_JS} (festivals).")
    
    new_chars = sorted(list(lunar_chars - existing_chars))
    print(f"Need to add {len(new_chars)} new characters.")
    
    if not new_chars:
        print("No new characters to add.")
        return

    # Find where to insert
    # We look for the end of FontCN16_Table
    # It ends with };
    # We should insert before the last }; of the table.
    
    # We can search for "const CH_CN FontCN16_Table[] = {"
    # then find the matching closing brace.
    # Or simpler: find "};" and assume the first one after start is the end? 
    # No, there might be other tables.
    
    start_marker = "const CH_CN FontCN16_Table[] = {"
    start_pos = content.find(start_marker)
    if start_pos == -1:
        print("Error: FontCN16_Table start not found.")
        return
        
    # Find the end of this table.
    # We can scan forward from start_pos counting braces?
    # Or look for "const CH_CN FontCN32_Table" and go back?
    next_table = "const CH_CN FontCN32_Table"
    end_pos = content.find(next_table, start_pos)
    
    if end_pos == -1:
        # Maybe it's the last thing in file
        end_pos = len(content)
    
    # Find the last "};" before end_pos
    insert_pos = content.rfind("};", start_pos, end_pos)
    
    if insert_pos == -1:
        print("Error: Could not find end of FontCN16_Table.")
        return
        
    # Generate new entries
    new_entries = []
    for char in new_chars:
        print(f"Generating bitmap for: {char}")
        new_entries.append(generate_entry(char))
        
    # Construct new content
    new_content = content[:insert_pos] + "\n".join(new_entries) + "\n" + content[insert_pos:]
    
    with open(FONT_FILE, 'w', encoding='utf-8') as f:
        f.write(new_content)
        
    print(f"Successfully added {len(new_chars)} characters to {FONT_FILE}.")

if __name__ == "__main__":
    main()
