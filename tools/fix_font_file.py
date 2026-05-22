import re
import os
from pathlib import Path

FONT_FILE = str(Path(__file__).resolve().parent.parent / "font_new_cn.c")

def fix_file():
    if not os.path.exists(FONT_FILE):
        print(f"Error: {FONT_FILE} not found.")
        return

    with open(FONT_FILE, 'r', encoding='utf-8') as f:
        content = f.read()

    # Regex to find cFONT structs
    # cFONT FontCN32 = {
    #   FontCN32_Table,
    #   ...
    #   { // 方
    #     ...
    #   }
    # };
    
    # We use a pattern that captures the whole struct
    cfont_pattern = re.compile(r'(cFONT\s+\w+\s*=\s*\{)(.*?)(\};)', re.DOTALL)
    
    # Regex to match a character block entry
    #   { // 方
    #     {0xE6, 0x96, 0xB9},
    #     {...}
    #   },?
    entry_pattern = re.compile(r'(\s*\{\s*//\s*.*?\n\s*\{.*?\},\n\s*\{.*?\}\n\s*\}\,?)', re.DOTALL)

    new_content = content
    
    # We need to iterate carefully. 
    # Since we are modifying the content (moving text), we should probably do it in passes or carefully track indices.
    # But since the source and destination are distinct, we can extract all moves first.
    
    moves = [] # List of (table_name, char_block_string)
    
    def replace_cfont(match):
        header = match.group(1)
        body = match.group(2)
        footer = match.group(3)
        
        # Extract table name from body
        # It's usually the first word followed by comma
        table_match = re.search(r'^\s*(\w+),', body.strip())
        if not table_match:
            # Maybe formatted differently, try just first word
            table_match = re.search(r'^\s*(\w+)', body.strip())
            
        if not table_match:
            print(f"Warning: Could not find table name in cFONT body: {body[:50]}...")
            return match.group(0) # No change
            
        table_name = table_match.group(1)
        
        # Find all char blocks in body
        found_entries = []
        def extract_entry(m):
            found_entries.append(m.group(1))
            return "" # Remove from body
            
        new_body = entry_pattern.sub(extract_entry, body)
        
        if found_entries:
            # Ensure the entries have trailing commas if needed, or handle insertion carefully
            # The regex includes the trailing comma if present.
            combined_entries = "".join(found_entries)
            moves.append((table_name, combined_entries))
            return header + new_body + footer
        else:
            return match.group(0)

    # Pass 1: Remove from cFONT and collect moves
    new_content = cfont_pattern.sub(replace_cfont, new_content)
    
    if not moves:
        print("No misplaced character blocks found.")
        return

    print(f"Found {len(moves)} sets of misplaced blocks.")

    # Pass 2: Insert into Tables
    for table_name, entries in moves:
        print(f"Moving entries to {table_name}...")
        
        # Find the table definition
        # const CH_CN FontCN32_Table[] = {
        # ...
        # };
        
        # We look for the start, then find the matching closing brace?
        # Or simpler: find the LAST "};" before the next table or end of file?
        # But wait, we have multiple tables.
        # We can look for `const CH_CN table_name[] = {`
        
        table_start_pattern = f"const CH_CN {table_name}[] = {{"
        start_pos = new_content.find(table_start_pattern)
        
        if start_pos == -1:
            print(f"Error: Table {table_name} not found!")
            continue
            
        # Find the end of this table.
        # It ends with `};`. 
        # But we need to be careful not to match the `};` of a nested struct (though CH_CN structs usually end with `},`).
        # The table array ends with `};`.
        
        # We can scan forward from start_pos.
        # To be safe, let's count braces.
        
        current_pos = start_pos + len(table_start_pattern)
        brace_count = 1
        insert_pos = -1
        
        while current_pos < len(new_content):
            char = new_content[current_pos]
            if char == '{':
                brace_count += 1
            elif char == '}':
                brace_count -= 1
                if brace_count == 0:
                    # Found the closing brace of the array
                    insert_pos = current_pos
                    break
            current_pos += 1
            
        if insert_pos != -1:
            # We want to insert BEFORE the closing brace
            # Check if previous entry has a comma.
            # We can just look back from insert_pos.
            
            # Prepare entries: ensure they start with newline if needed
            entries_to_insert = entries
            if not entries_to_insert.strip():
                continue

            # Ensure comma on the item before insertion
            # Look at text before insert_pos
            pre_text = new_content[:insert_pos].rstrip()
            suffix = ""
            if not pre_text.endswith(',') and not pre_text.endswith('{'): 
                 # If it's not empty table (endswith '{'), add comma
                 suffix = ","
            
            # Add suffix to the PREVIOUS content
            # Actually, let's just prepend a comma to our new entries if needed?
            # Or append comma to the previous text.
            
            # Safer: Insert `,\n` before our entries if the previous char isn't a comma.
            # But simpler: Just ensure the previous entry has a comma.
            
            insertion = entries_to_insert
            # Ensure proper formatting
            # If the last entry in entries_to_insert doesn't have a comma, it's fine for the last element,
            # but usually in C arrays we like trailing commas.
            if not insertion.strip().endswith(','):
                insertion = insertion.rstrip() + "," + insertion[len(insertion.rstrip()):]

            # Construct new string
            # Check if we need to add a comma to the existing last element
            prefix = new_content[:insert_pos]
            last_char_idx = len(prefix.rstrip()) - 1
            if prefix.rstrip()[-1] != ',' and prefix.rstrip()[-1] != '{':
                 # Insert comma
                 # Find where the non-whitespace ends
                 last_non_ws = len(prefix.rstrip())
                 prefix = prefix[:last_non_ws] + "," + prefix[last_non_ws:]
            
            new_content = prefix + "\n" + insertion + new_content[insert_pos:]
            
        else:
            print(f"Error: Could not find closing brace for {table_name}")

    with open(FONT_FILE, 'w', encoding='utf-8') as f:
        f.write(new_content)
    print("Fix complete.")

if __name__ == "__main__":
    fix_file()
