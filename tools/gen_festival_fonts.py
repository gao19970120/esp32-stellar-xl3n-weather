
import os
import re
from PIL import Image, ImageFont, ImageDraw
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TTF_PATH = str(ROOT / "assets" / "fonts" / "FZCHAOZYTJW.TTF")
FONT_FILE = str(ROOT / "font_new_cn.c")
FONT_SIZE = 16

# List of festival characters identified from lunar.js
FESTIVAL_CHARS = [
    '除', '夕', '春', '节', '元', '宵', '龙', '头', '端', '午', 
    '七', '中', '秋', '重', '阳', '腊', '八', '旦', '情', '人', 
    '妇', '女', '植', '树', '消', '费', '者', '权', '益', '日', 
    '劳', '动', '青', '年', '儿', '童', '愚', '建', '党', '军', 
    '教', '师', '国', '庆', '万', '圣', '前', '夜', '平', '安', 
    '诞'
]

def get_existing_chars(content):
    # Match entries like: { // 气
    # or look for the hex bytes
    existing = set()
    # Simple regex to find comments which usually indicate the character
    # But reliable way is to parse the hex bytes? No, comments are easier if consistent.
    # The file format seems consistent: { // char
    matches = re.findall(r'\{\s*//\s*(.)', content)
    for m in matches:
        existing.add(m)
    return existing

def glyph_to_bitmap(char):
    img = Image.new("1", (FONT_SIZE, FONT_SIZE), 0)
    draw = ImageDraw.Draw(img)
    font = ImageFont.truetype(TTF_PATH, FONT_SIZE)
    
    # Draw character centered or top-left.
    # Adjust offset if necessary. Standard fonts usually render okay at (0,0) or (0, -something)
    # Since we want to match existing style, let's try (0,0) first.
    # Note: Chinese characters in 16x16 often need careful alignment.
    # FZCHAOZYTJW might have specific metrics.
    # Let's try to center it if it's small? No, usually top-left with baseline.
    # For 16x16 fullwidth characters, (0,0) is standard.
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

def main():
    if not os.path.exists(TTF_PATH):
        print(f"Error: {TTF_PATH} not found.")
        return

    with open(FONT_FILE, 'r', encoding='utf-8') as f:
        content = f.read()

    existing_chars = get_existing_chars(content)
    print(f"Found {len(existing_chars)} existing characters.")

    # Find FontCN16_Table start and end
    table_start_marker = "const CH_CN FontCN16_Table[] = {"
    start_idx = content.find(table_start_marker)
    if start_idx == -1:
        print("Error: FontCN16_Table not found.")
        return

    # We need to find the closing brace of the table.
    # It should be the closing brace before the next declaration or EOF.
    # But since it's an array, it ends with "};".
    # Let's search for "};" after start_idx.
    # However, there might be nested braces (though not in this C struct array).
    # Safe bet: search for the next "};" that closes the array.
    # Actually, we can just look for the last "};" *before* the next variable declaration or section.
    # But wait, FontCN16_Table is likely followed by something else.
    # Let's look at the file content again.
    
    # We can iterate through the file to find the insertion point.
    # The file seems to have multiple tables.
    # We want to insert into FontCN16_Table.
    
    # Let's extract the FontCN16_Table block.
    # We can rely on indentation?
    # Or just find the first "};" after the start marker?
    # But the struct entries also have "},".
    # The array close is "};".
    
    end_idx = content.find("};", start_idx)
    if end_idx == -1:
        print("Error: Could not find end of FontCN16_Table.")
        return
        
    # Check if there are other "};" inside (unlikely for this structure).
    # But entries end with "},". The array ends with "};".
    
    # Identify missing chars
    missing_chars = [c for c in FESTIVAL_CHARS if c not in existing_chars]
    print(f"Missing characters: {len(missing_chars)}")
    print(missing_chars)
    
    if not missing_chars:
        print("No missing characters.")
        return

    new_entries = []
    for char in missing_chars:
        print(f"Generating for {char}...")
        new_entries.append(generate_entry(char))
    
    new_content_block = "\n" + "\n".join(new_entries) + "\n"
    
    # Insert before the closing brace
    # The closing brace is at end_idx.
    # We should insert before it.
    
    # To be safe, let's verify context.
    # The char immediately before end_idx should be whitespace or newline or the last entry's comma?
    # In C, trailing comma is allowed.
    
    updated_content = content[:end_idx] + new_content_block + content[end_idx:]
    
    with open(FONT_FILE, 'w', encoding='utf-8') as f:
        f.write(updated_content)
        
    print("Updated font_new_cn.c")

if __name__ == "__main__":
    main()
