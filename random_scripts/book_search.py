import argparse
import json
from pathlib import Path


def extract_window_types(root_folder: str, target_string: str, value_index: int) -> set[str]:
    unique_values = set()
    folder = Path(root_folder)

    # Walk recursively through all files
    for file_path in folder.rglob("*"):
        # Process files ending with .json or files without extension
        if file_path.is_file() and (file_path.suffix == ".json" or file_path.suffix == ""):
            try:
                with open(file_path, "r", encoding="utf-8") as f:
                    data = json.load(f)

                # Safe navigation through importGridList -> rows -> strings
                grid_list = data.get("importGridList", [])
                for grid in grid_list:
                    rows = grid.get("rows", [])
                    for row in rows:
                        strings = row.get("strings", [])
                        
                        # Check the requested value in strings[0] and collect the requested index.
                        if len(strings) > value_index and strings[0] == target_string:
                            unique_values.add(strings[value_index])

            except (json.JSONDecodeError, UnicodeDecodeError, PermissionError):
                # Skip invalid JSONs, non-text files, or unreadable files
                continue

    return unique_values


if __name__ == "__main__":
    parser = argparse.ArgumentParser(
        description="Find unique strings[4] values for rows matching strings[0]."
    )
    parser.add_argument("directory", help="Directory to search recursively")
    parser.add_argument("target_string", help="Value to match against strings[0]")
    parser.add_argument(
        "value_index",
        type=int,
        choices=range(1, 15),
        help="Index in strings to collect (1–14)",
    )
    args = parser.parse_args()

    results = extract_window_types(args.directory, args.target_string, args.value_index)
    
    print(f"Found {len(results)} unique value(s):")
    for val in sorted(results):
        print(f"- {val}")
