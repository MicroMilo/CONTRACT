import copy
import json
import logging
from pathlib import Path
from typing import Any, Dict, List, Tuple

import yaml
from config import (
    MAX_LLM_GENERATION_TIMES,
    library_output_file,
    library_output_file_with_comments,
    library_spec_database_file,
    system_prompt,
    user_prompt,
)
from library_function_util import get_functions_with_comments
from openai import OpenAI

logging.basicConfig(level=logging.INFO, format='%(levelname)s - %(message)s')

def parse_llm_result(llm_result):
    """
    parse the llm result to the json object
    As for the instablility of llm, we need to use `try catch` to format the llm result
    """
    try:
        return json.loads(llm_result)
    except Exception as e:
        # print(f"Error parsing LLM result: {e}")
        return None


def prompt_llm4library(system_prompt, user_prompt, model="deepseek-chat", config_path="config.yaml"):
    """
    parse the input specification to get the effect of the function
    """
    config_yaml_file = Path(config_path)
    with open(config_yaml_file, "r", encoding="utf-8") as f:
        config = yaml.safe_load(f)
    client = OpenAI(api_key=config["api"]["key"], base_url=config["api"]["url"])

    messages = [
        {"role": "system", "content": system_prompt},
        {"role": "user", "content": user_prompt}
    ]

    response = client.chat.completions.create(
        model=model,
        messages=messages,
        response_format={'type': 'json_object'}
    )

    return parse_llm_result(response.choices[0].message.content)


def is_pointer_type(type_str: str) -> bool:
    """Checks if a type string is a pointer type."""
    return isinstance(type_str, str) and '*' in type_str

def _apply_heuristic_rules(
    assertions: List[Dict[str, Any]],
    type_str: str,
    target_name: str,
    log_msg: List[str]
) -> bool:
    """
    Applies heuristic rules to a set of assertions for a target.
    This is the core validation logic, adapted for the new schema.
    
    Returns:
        bool: False if a fatal error is found (reject), True otherwise.
    """
    if not assertions:
        return True

    dims = {a.get("dimension"): a.get("state") for a in assertions if "dimension" in a and "state" in a}
    is_ptr = is_pointer_type(type_str)

    # --- REJECT RULES (Fatal Errors) ---

    if is_ptr and "PointerStatus" not in dims:
        log_msg.append(f"Rejected: Pointer '{target_name}' is missing the essential 'PointerStatus' dimension.")
        return False

    if is_ptr:
        pointer_status = dims.get("PointerStatus")

        # ADAPTATION: Using new state values ("Valid")

        # FIXME there is no need for every state
        # if pointer_status == "Valid":
        #     for required_dim in ["MemoryStatus", "AllocationType"]:
        #         if required_dim not in dims:
        #             log_msg.append(f"Rejected: 'Valid' pointer '{target_name}' is missing required dimension '{required_dim}'.")
        #             return False

    # --- CORRECT RULES (Fixable Errors) ---
    
    indices_to_remove = []
    if not is_ptr and "PointerStatus" in dims:
        log_msg.append(f"Corrected: Removed 'PointerStatus' from non-pointer target '{target_name}'.")
        indices_to_remove.extend(i for i, a in enumerate(assertions) if a.get("dimension") == "PointerStatus")

    # ADAPTATION: Using new state values ("Null", "Dangling")
    if is_ptr and pointer_status in ["Null", "Dangling"] and "MemoryStatus" in dims:
        log_msg.append(f"Corrected: Removed 'MemoryStatus' from '{pointer_status}' pointer '{target_name}' as it's inapplicable.")
        indices_to_remove.extend(i for i, a in enumerate(assertions) if a.get("dimension") == "MemoryStatus")
        
    for i in sorted(list(set(indices_to_remove)), reverse=True):
        del assertions[i]

    return True

def verify_and_correct_llm_result(
    func_info: Dict[str, Any],
    llm_result: Dict[str, Any],
    log_msg: List[str]
) -> Tuple[bool, Dict[str, Any]]:
    """
    Verify the LLM result to ensure it meets the expected format
    1. verify the structure of the llm result first
    2. as for the content, we use heuristic to verify the content
        - if the type primitive, it should not have pointer status
        - if the type is pointer, it should have pointer status and the memory status and allocation type
        - if the return type is void, the `retVal` effect should be removed
        - if the type has const modifier, the memory status should not be changed
        - if pointerStatus is `NULL` or `Dangling`, the memory status should not be changed
        - if pointerStatus is `Valid`, the memory status should not be NULL

    Verifies and corrects an LLM result based on the new schema.
    """
    result_copy = copy.deepcopy(llm_result)
    params = func_info.get("parameters", [])

    if not isinstance(result_copy, dict) or "results" not in result_copy:
        log_msg.append("Rejected: The LLM result is not a dictionary or is missing the top-level 'results' key.")
        return (False, llm_result)

    # ADAPTATION: Process the new 'requires' structure.
    for target_key, requirement in result_copy.get("requires", {}).items():
        if target_key.startswith("arg"):
            try:
                arg_idx = int(target_key[3])
                if not (0 <= arg_idx < len(params)):
                    logging.warning(f"Requirement found for out-of-bounds argument '{target_key}'. Skipping.")
                    continue
                
                if not _apply_heuristic_rules(
                    assertions=requirement.get("assertions", []),
                    type_str=params[arg_idx],
                    target_name=f"requirement for {target_key}",
                    log_msg=log_msg
                ):
                    return (False, llm_result)
            except (ValueError, IndexError):
                log_msg.append(f"Rejected: Invalid requirement key '{target_key}'.")
                return (False, llm_result)

    # Process the 'results' array.
    for result in result_copy.get("results", []):
        effect = result.get("effect")
        if not effect:
            continue

        # Correctable Rule: 'void' return type should not have a 'retVal' effect.
        if func_info.get("return_type") == "void" and "retVal" in effect:
            log_msg.append("Corrected: Removed 'retVal' effect for 'void' return type.")
            del effect["retVal"]
        
        # ADAPTATION: Process the new 'effect' structure.
        for target_key, target_effect in effect.items():
            assertions = target_effect.get("assertions", [])
            if not assertions:
                continue

            if target_key == "retVal":
                if not _apply_heuristic_rules(assertions, func_info.get("return_type"), "retVal", log_msg):
                    return (False, llm_result)
            elif target_key.startswith("arg"):
                try:
                    arg_idx = int(target_key[3])
                    if not (0 <= arg_idx < len(params)):
                        logging.warning(f"Effect found for out-of-bounds argument '{target_key}'. Skipping.")
                        continue
                    
                    if not _apply_heuristic_rules(assertions, params[arg_idx], target_key, log_msg):
                        return (False, llm_result)
                except (ValueError, IndexError):
                    log_msg.append(f"Rejected: Invalid effect key '{target_key}'.")
                    return (False, llm_result)

    log_msg.append("Verification successful (with potential auto-corrections).")
    return (True, result_copy)


def wrapper_llm_result(func_info, llm_result):
    """
    wrapper the llm result to the `specification` format
    """
    spec = {
        "name": func_info.get("name", ""),
        "qualified_name": func_info.get("qualified_name", ""),
        "requires": llm_result.get("requires", []),
        "results": llm_result.get("results", []),
    }
    return spec


def generate_library_specifications():
    """
    1. Load input specifications using `get_functions_with_comments`.
    2. For each function, build the user prompt and query the LLM, retrying up to MAX_LLM_GENERATION_TIMES if verification fails.
    3. Append new results to the existing JSON array in `library_spec_database_file`.
    4. Dump failed func_info to a separate file.
    """
    functions_with_comments = get_functions_with_comments(
        library_output_file,
        library_output_file_with_comments,
        library_spec_database_file
    )
    results = []
    failed = []
    for func_info in functions_with_comments:
        attempts = 0
        llm_result = None
        feedback_for_llm = []
        while attempts < MAX_LLM_GENERATION_TIMES:
            func_user_prompt = user_prompt + json.dumps(func_info) + "\n".join(feedback_for_llm)
            llm_result = prompt_llm4library(system_prompt, func_user_prompt)
            is_valid, processed_result = verify_and_correct_llm_result(
                func_info, 
                llm_result,
                feedback_for_llm
            )
            if is_valid:
                llm_result = wrapper_llm_result(func_info, processed_result)
                results.append(llm_result)
                break
            # print log
            logging.warning(f"LLM result verification failed for {func_info['name']}. Attempt {attempts + 1}/{MAX_LLM_GENERATION_TIMES}.")
            # print(llm_result)
            logging.warning(f"Feedback for LLM: {feedback_for_llm}")
            attempts += 1
        else:
            failed.append(func_info)

    # print("llm result ================ ")
    # print(json.dumps(results, indent=4))
    # print("================================")

    existing = []
    db_path = Path(library_spec_database_file)
    if db_path.exists():
        try:
            with open(db_path, "r", encoding="utf-8") as f:
                existing = json.load(f)
                if not isinstance(existing, list):
                    existing = []
        except Exception:
            existing = []
    existing.extend(results)
    with open(db_path, "w", encoding="utf-8") as f:
        json.dump(existing, f, indent=4)

    # Dump failed func_info to a separate file
    failed_file = db_path.with_name(db_path.stem + "_failed.json")
    if failed:
        with open(failed_file, "w", encoding="utf-8") as f:
            json.dump(failed, f, indent=4)

    return results


if __name__ == "__main__":
    # --- Example Data (New Schema) ---
    func_info_example = {
        "name": "create_buffer",
        "parameters": ["int"],  # e.g., size
        "return_type": "char *"
    }

    llm_result_example = {
        "requires": {
            "arg0": { # This is an 'int', so PointerStatus is invalid.
                "assertions": [
                    { "dimension": "PointerStatus", "state": "Valid" }
                ]
            }
        },
        "results": [
            {
                "id": 0,
                "condition": {"op": "NEQ", "value": "NULL"},
                "effect": {
                    "retVal": { # This is a pointer, it's correct.
                        "assertions": [
                            { "dimension": "PointerStatus", "state": "Valid" },
                            { "dimension": "MemoryStatus", "state": "Uninit" },
                            { "dimension": "AllocationType", "state": "Heap" }
                        ]
                    }
                }
            }
        ]
    }

    # --- Execution ---

    feedback_for_llm = []
    is_valid, processed_result = verify_and_correct_llm_result(
        func_info_example,
        llm_result_example,
        feedback_for_llm
    )

    # print(f"Verification successful: {is_valid}")
    # print("\n--- Feedback Log ---")
    for msg in feedback_for_llm:
        # print(f"- {msg}")
        pass

    # print("\n--- Corrected Result (if any) ---")
    import json
    # print(json.dumps(processed_result, indent=4))

    # Expected Output:
    # Verification successful: True
    #
    # --- Feedback Log ---
    # - Corrected: Removed 'PointerStatus' from non-pointer target 'requirement for arg0'.
    # - Verification successful (with potential auto-corrections).
    #
    # --- Corrected Result (if any) ---
    # {
    #     "requires": {
    #         "arg0": {
    #             "assertions": []
    #         }
    #     },
    #     "results": [
    # ... (rest of the structure remains)
    #     ]
    # }
