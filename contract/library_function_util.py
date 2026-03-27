import json
import os
import sys
from config import library_output_file, library_output_file_with_comments


def find_comment_above_line(filepath, target_line_num):
    """
    according to the line where the function is defined, find the comment above the line
    """
    if filepath == "unknown":
        # print("Warning: filepath is 'unknown', skipping comment search.")
        return None

    with open(filepath, 'r', encoding='utf-8') as f:
        lines = f.readlines()

    if not (0 < target_line_num <= len(lines)):
        return None

    # print(f"target_line_num: {target_line_num}")

    current_line_index = target_line_num - 1 - 1
    comment_lines = []
    in_multiline_comment = False
    multiline_comment_buffer = []
    last_comment_end = -1

    while current_line_index >= 0:
        line = lines[current_line_index].strip()
        original_line = lines[current_line_index].rstrip()

        if '*/' in line and not in_multiline_comment:
            if '/*' in line and line.find('/*') < line.find('*/'):
                comment_lines.append(original_line)
                last_comment_end = current_line_index
            else:
                in_multiline_comment = True
                multiline_comment_buffer.append(original_line)

        elif '/*' in line and in_multiline_comment:
            multiline_comment_buffer.append(original_line)
            if last_comment_end == -1 or current_line_index == last_comment_end - 1:
                comment_lines.extend(reversed(multiline_comment_buffer))
            else:
                if comment_lines:
                    comment_lines.append('')
                comment_lines.extend(reversed(multiline_comment_buffer))
            in_multiline_comment = False
            last_comment_end = current_line_index
            multiline_comment_buffer = []

        elif in_multiline_comment:
            multiline_comment_buffer.append(original_line)
        elif line.startswith('//'):
            if last_comment_end == -1 or current_line_index == last_comment_end - 1:
                comment_lines.append(original_line)
            else:
                if comment_lines:
                    comment_lines.append('')
                comment_lines.append(original_line)
            last_comment_end = current_line_index
        elif not line and not in_multiline_comment:
            comment_lines.append(original_line)
        elif not in_multiline_comment:
            break

        current_line_index -= 1

    while comment_lines and not comment_lines[0].strip():
        comment_lines.pop(0)
    while comment_lines and not comment_lines[-1].strip():
        comment_lines.pop()

    return "\n".join(comment_lines) if comment_lines else None


def get_functions_with_comments(input_json_path, output_json_path, library_spec_database_path=None):
    """
    read the input json file and add the comments to the functions
    """
    if os.path.exists(output_json_path):
        input_mtime = os.path.getmtime(input_json_path)
        output_mtime = os.path.getmtime(output_json_path)
        if output_mtime >= input_mtime:
            # Check if the file is not empty before loading
            if os.path.getsize(output_json_path) > 0:
                with open(output_json_path, 'r', encoding='utf-8') as f:
                    try:
                        return json.load(f)
                    except json.JSONDecodeError:
                        # The file is not empty but contains invalid JSON.
                        # We can log this and proceed to regenerate the file.
                        # print(f"Warning: Could not decode JSON from {output_json_path}. "
                        #       "It will be regenerated.")
                        pass
            # If the file is empty, fall through to regenerate it.

    # 使用哈希表存储 function name，便于快速查找
    library_db = {}
    keyword = "qualified_name"
    if library_spec_database_path and os.path.exists(library_spec_database_path):
        with open(library_spec_database_path, 'r', encoding='utf-8') as f:
            try:
                raw_db = json.load(f)
                # 只保留 functionname 字段，转换为 name->True 的哈希表
                if isinstance(raw_db, list):
                    library_db = {item[keyword]: True for item in raw_db if keyword in item}
                else:
                    library_db = {}
            except json.JSONDecodeError:
                # 文件为空或不是有效的JSON
                library_db = {}

    functions_data = []
    with open(input_json_path, 'r', encoding='utf-8') as f:
        """
        we should deduplication about the line
        TODO: what's more, we should exclude those who has been analyzed before this time.
        """
        visited = {}
        for line in f:
            line = line.strip()
            if line:
                line_json = json.loads(line)
                uuid = str(line_json[keyword])
                if uuid in visited:
                    continue
                if uuid in library_db:
                    continue
                visited[uuid] = "true"
                functions_data.append(line_json)

    for func_info in functions_data:
        header_path = func_info['header_path']
        lineno = func_info['lineno']

        if isinstance(header_path, str) and isinstance(lineno, int) and lineno > 0:
            # print(
            #     f"Processing: {func_info.get('name', 'N/A')} in {header_path}:{lineno}")
            comment_text = find_comment_above_line(header_path, lineno)
            func_info['comment'] = comment_text
            # print(f"comment_text: {comment_text}")
            # print('-------dividing line--------\n\n')
        else:
            # print(
            #     f"Warning: Invalid header_path or lineno for function {func_info.get('name', 'N/A')}. Skipping comment search.", file=sys.stderr)
            func_info['comment'] = None

    with open(output_json_path, 'w', encoding='utf-8') as f:
        json.dump(functions_data, f, indent=4, ensure_ascii=False)
    # print(
    #     f"\nSuccessfully processed and wrote results to {output_json_path}")

    return functions_data


if __name__ == "__main__":
    get_functions_with_comments(library_output_file,
                                library_output_file_with_comments)
