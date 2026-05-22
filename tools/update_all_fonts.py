import sys
import os
import re
from PIL import Image, ImageFont, ImageDraw
from pathlib import Path

# Usage: python update_all_fonts.py [chars_to_add]
# Example: python update_all_fonts.py "方小今天"
# If no arguments provided, uses default list.

ROOT = Path(__file__).resolve().parent.parent
TTF_PATH = str(ROOT / "assets" / "fonts" / "FZCHAOZYTJW.TTF")
FONT_FILE = str(ROOT / "font_new_cn.c")
CHARS_TO_ADD = [] # Default empty, will read from args

TABLES = [
    {"name": "FontCN32_Table", "size": 32},
    {"name": "FontCN24_Table", "size": 24},
    {"name": "FontCN20_Table", "size": 20},
    {"name": "FontCN16_Table", "size": 16},
    {"name": "FontCN12_Table", "size": 12},
]

def glyph_to_bitmap(char, font_size):
    width_bytes = (font_size + 7) // 8
    img = Image.new("1", (font_size, font_size), 0)
    draw = ImageDraw.Draw(img)
    try:
        font = ImageFont.truetype(TTF_PATH, font_size)
    except IOError:
        print(f"Error loading font {TTF_PATH}")
        return []
        
    # Draw text at (0,0)
    # Note: Some fonts might need offset adjustment, but assuming standard here
    # For some fonts, we might need to adjust offset to center the character
    # But for now, we use (0,0) as base.
    draw.text((0, 0), char, fill=1, font=font)
    
    bitmap = []
    for y in range(font_size):
        for b in range(width_bytes):
            byte_val = 0
            for bit in range(8):
                x = b * 8 + bit
                if x < font_size:
                    if img.getpixel((x, y)):
                        byte_val |= (1 << (7 - bit))
            bitmap.append(byte_val)
    return bitmap

def generate_entry(char, font_size):
    utf8_bytes = list(char.encode('utf-8'))
    while len(utf8_bytes) < 3:
        utf8_bytes.append(0)
    
    idx_str = ", ".join(f"0x{b:02X}" for b in utf8_bytes)
    bitmap = glyph_to_bitmap(char, font_size)
    msk_str = ", ".join(f"0x{b:02X}" for b in bitmap)
    
    entry = f"  {{ // {char}\n"
    entry += f"    {{{idx_str}}},\n"
    entry += f"    {{{msk_str}}}\n"
    entry += "  },"
    return entry

def main():
    global CHARS_TO_ADD
    
    if len(sys.argv) > 1:
        input_str = sys.argv[1]
        # Remove duplicates and sort
        CHARS_TO_ADD = sorted(list(set(input_str)))
    else:
        print("Usage: python update_all_fonts.py <characters>")
        print("Example: python update_all_fonts.py \"你好世界\"")
        # Default list for testing or if user forgets
        if not CHARS_TO_ADD:
             # Just return or prompt? 
             # Let's keep the hardcoded ones as fallback or just exit
             print("No characters specified. Exiting.")
             return

    print(f"Characters to add: {CHARS_TO_ADD}")

    if not os.path.exists(TTF_PATH):
        print(f"Error: {TTF_PATH} not found.")
        return

    if not os.path.exists(FONT_FILE):
        print(f"Error: {FONT_FILE} not found.")
        return

    with open(FONT_FILE, 'r', encoding='utf-8') as f:
        content = f.read()

    # We only need the reverse pass logic.
    final_content = content
    
    # Process tables in reverse order so insertions don't affect previous table positions
    for table in reversed(TABLES):
        table_name = table["name"]
        font_size = table["size"]
        print(f"Processing {table_name} (size {font_size})...")
        
        start_marker = f"const CH_CN {table_name}[] = {{"
        start_pos = final_content.find(start_marker)
        if start_pos == -1:
            print(f"Warning: {table_name} not found. Skipping.")
            continue
            
        # Find end of this table (start of next table OR start of cFONT)
        search_start = start_pos + len(start_marker)
        
        # Look for next table start OR cFONT definition
        # The error was caused because we searched for "const CH_CN" only, missing "cFONT" structs which also follow tables.
        match = re.search(r"(const CH_CN \w+\[\] = \{)|(cFONT \w+ = \{)", final_content[search_start:])
        
        if match:
            next_table_pos = search_start + match.start()
        else:
            next_table_pos = len(final_content)
            
        table_content = final_content[start_pos:next_table_pos]
        
        insert_rel_pos = table_content.rfind("};")

        if insert_rel_pos == -1:
            print(f"Error: Could not find end of {table_name}. Skipping.")
            continue
            
        insert_pos = start_pos + insert_rel_pos
        
        existing_chars = set()
        matches = re.findall(r'\{\s*//\s*(.)', table_content)
        for m in matches:
            existing_chars.add(m)
            
        chars_to_add_here = [c for c in CHARS_TO_ADD if c not in existing_chars]
        
        if not chars_to_add_here:
            print(f"  All characters already exist in {table_name}.")
            continue
            
        print(f"  Adding: {chars_to_add_here}")
        
        # Check if the last item has a comma. If not, add one.
        # We look at the content before insert_pos
        # We can look backwards from insert_pos in final_content
        # Skip whitespace/newlines
        scan_pos = insert_pos - 1
        while scan_pos > start_pos and final_content[scan_pos].isspace():
            scan_pos -= 1
        
        last_char = final_content[scan_pos]
        prefix_str = ""
        if last_char != ',' and last_char != '{':
            # Need to insert a comma after the last entry
            # But we can't easily insert at scan_pos+1 because we are constructing a new string
            # Easier way: modify final_content to include comma
            final_content = final_content[:scan_pos+1] + "," + final_content[scan_pos+1:]
            # Update insert_pos because we added a char
            insert_pos += 1

        new_entries_str = "\n" + "\n".join(generate_entry(char, font_size) for char in chars_to_add_here)
        
        # Insert before };
        final_content = final_content[:insert_pos] + new_entries_str + "\n" + final_content[insert_pos:]
        
    with open(FONT_FILE, 'w', encoding='utf-8') as f:
        f.write(final_content)
    print("Done.")

if __name__ == "__main__":
    main()
