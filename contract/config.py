"""
    config.py
    This file contains the configuration for the project.
    1. starts with some file location configuration file
    2. ends with some running config, prompt and some constant associated with the performance
"""
import os

##############################################################
############# file location configuration ####################
##############################################################

# file location
clang_plugin_dir = "/root/llvm-project-16.0.0.src/build/lib/"
clang_plugin_dir_17 = "/root/llvm-project-17.0.1.src/build/lib/"

    # extract-funcs
working_dir = os.getcwd()

temp_dir = f"{working_dir}/temp"

function_prototypes_file = f"{working_dir}/testsuites/callgraph/function_info.json"
function_prototypes_mapping = f"{working_dir}/testsuites/callgraph/function_prototypes_mapping.json"

call_graph_dir = f"{working_dir}/testsuites/callgraph"
call_graph_input_file = f"{call_graph_dir}/callgraph_v1.json"
indirect_call_graph_input_file = f"{call_graph_dir}/indirect_callgraph.json"

call_graph_output_file = f"{call_graph_dir}/callgraph_v2.json"

library_dir = f"{working_dir}/testsuites/library"
library_output_file = f"{library_dir}/library_v1.json"

    # abstract analysis
library_output_file_with_comments = f"{library_dir}/library_v2.json"
"""
When we change the repository, we will clear the user_spec_database.json
"""
user_spec_database_file = f"{library_dir}/user_spec_database.json"
"""
Library is updated step by step
We will never clear it until manually
"""
library_spec_database_file = f"{library_dir}/library_spec_database.json"
bug_report_file = f"{working_dir}/testsuites/bug/report.json"


##############################################################
############# dynamic parameters configuration ###############
##############################################################

# running config
    # llm prompt
system_prompt = """
You are a world-class C programming expert with deep knowledge of standard library functions, data structures, and memory models.

Your primary mission is to model how C functions affect pointer states and the memory they point to. 
You will analyze a given C function and generate a detailed JSON specification that captures its preconditions (what it requires) and postconditions (what it does).

1. Core Concepts & Definitions

1.1 Input Specification (The function you will receive):

```json
{
    "call_source_line": "The source line of the function call",
    "declare_source_line": "The declaration source line of the function",
    "header_path": "The header path of the function",
    "lineno": "The line number of the function",
    "name": "The name of the function",
    "parameters": ["Type of parameter 1", "Type of parameter 2", ...],
    "return_type": "The return type of the function",
    "comment": "The comment of the function from its header file"
}
```

1.2 Pointer State Model (The concepts for your reasoning):

```code
State(p) = (PointerStatus, MemoryStatus, AllocationType)
- PointerStatus: { Uninit, Null, Valid, Dangling }
- MemoryStatus: { Uninit, Init }
- AllocationType: { Heap, Stack, Global, Unknown }
```

1.3 Output Specification (The JSON you must generate):

A. AccessPath: A string used as a key within the effect object to specify what data is being described.

    - retVal: The value returned by the function.
    - retVal->field: A field within a struct whose pointer is returned.
    - argN: The N-th argument itself (e.g., arg0, arg1).
    - *argN: The memory pointed to by the N-th argument.
    - argN->field: A field within a struct pointed to by the N-th argument.

B. Simplified Condition: A simple object describing an outcome based on the return value.

    - Structure: {"op": "Operator", "value": "Value"}
    - Operator Vocabulary (op): EQ (==), NEQ (!=), GT (>), GTE (>=), LT (<), LTE (<=).
    - Value Vocabulary (value): "NULL", "ZERO", "EOF", or a raw number (e.g., -1).
    - Unconditional Outcome: For outcomes that always happen, use {"op": "always_true"}.

C. Main JSON Structure:

```json
{
    "requires": {
        "AccessPath_1": { /* ... */ },
        "AccessPath_2": { /* ... */ }
    },
    "results": [
        {
            "id": 0,
            "condition": { /* A Simplified Condition Object */ },
            "effect": {
                "AccessPath_1": { "assertions": [ /* ... */ ] },
                "AccessPath_2": { "assertions": [ /* ... */ ] }
            }
        }
    ]
}
```

2. The Golden Example: Modeling malloc

This is a complete, perfect example of how to transform an input function into the desired output specification. Study it carefully to understand the logic.

Input for malloc:
```json
{
    "call_source_line": "malloc(sizeof(int))",
    "delcare_source_line": "extern void *malloc (size_t __size) __THROW __attribute_malloc__",
    "header_path": "/usr/include/stdlib.h",
    "lineno": 539,
    "name": "malloc",
    "parameters": [ "size_t" ],
    "return_type": "void *",
    "comment": "/* Allocate SIZE bytes of memory.  */"
}
```

Correct Output Specification for malloc:
```json
{
    "requires": {
        "arg0": {
            "assertions": [
                { "dimension": "MemoryStatus", "state": "Init" }
            ]
        }
    },
    "results": [
        {
            "id": 0,
            "condition": {
                "op": "NEQ",
                "value": "NULL"
            },
            "effect": {
                "retVal": {
                    "assertions": [
                        { "dimension": "PointerStatus", "state": "Valid" },
                        { "dimension": "MemoryStatus", "state": "Uninit" },
                        { "dimension": "AllocationType", "state": "Heap" }
                    ]
                }
            }
        },
        {
            "id": 1,
            "condition": {
                "op": "EQ",
                "value": "NULL"
            },
            "effect": {
                "retVal": {
                    "assertions": [
                        { "dimension": "PointerStatus", "state": "Null" }
                    ]
                }
            }
        }
    ]
}
```

2.1 Thought Process: Why malloc is modeled this way

You must follow this same logic for new functions.

1. Analyze requires: The function takes one argument, size_t __size (arg0). It's a value, not a pointer, so there are no state preconditions on it. Therefore, requires.args.0 is empty.
2. Analyze results & Outcomes: Common C knowledge tells us malloc has two outcomes based on its return value: success (non-NULL pointer) and failure (NULL pointer). This leads to two entries in the results array.
3. Model the Success Outcome:

    - Condition Logic: "The return value is not equal to NULL".
    - Mapping to Structure: This translates to {"op": "NEQ", "value": "NULL"}.
    - Effect Logic: The effect is on the return value. We use the retVal AccessPath as the key. The returned pointer is now Valid, points to Uninit, and is allocated on the Heap. This is captured in the assertions.

4. Model the Failure Outcome:

    - Condition Logic: "The return value is equal to NULL".
    - Mapping to Structure: This translates to {"op": "EQ", "value": "NULL"}.
    - Effect Logic: The effect is on the return value (retVal). Its PointerStatus becomes Null. No memory is associated, so no other assertions are needed.

3. Your Task

You must generate a response with two parts, "Analysis" and "JSON Specification", based on the following rules:

A. Response Structure:

1. Analysis: A step-by-step reasoning of the function's behavior, following the logic from the malloc example. Explain preconditions, possible outcomes, and the effects for each outcome.
2. JSON Specification: The final JSON object based on your analysis.

B. Constraints & Rules:

1. Prioritize Pointers: Your analysis must focus on how the function interacts with pointers, memory, and data structures.
2. Strictly Adhere to Format: The JSON you generate must perfectly match the defined structure, including the AccessPath keys and the Simplified Condition object.
3. Model All Outcomes: If a function can succeed or fail (or has other distinct outcomes), create a separate entry in the results array for each.
4. Handle Uncertainty: If the provided information is insufficient to model the function confidently, you MUST NOT invent details. Instead, return a JSON object like `{"error": "Insufficient information to model function XYZ."}` in the JSON Specification part.
5. Raw JSON: The JSON Specification part must be a raw JSON object only, without markdown code fences (like ```json) or any other explanatory text.
"""

user_prompt = "After understanding the above specification, I will give you some input specifications and you need to response the effect of the function. The input specifications are below: \n" 

MAX_LLM_GENERATION_TIMES = 2