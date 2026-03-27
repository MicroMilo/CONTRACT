import argparse
import shutil
import time
import json

from call_graph_util import *
from clang_analyze_util import *
from config import *
from csa_report_clean import csa_report_cleaner

project_dir = None


def clean_file(filename):
    with open(filename, "w") as f:
        f.write("")


def step0_cleanup():
    print("Step0: Cleanup start!")
    remake_new_dir("temp")
    compile_database_file = project_dir + os.sep + "compile_commands.json"
    if not os.path.exists(compile_database_file):
        print(
            "\ncompile database not exist! Please make sure that there is a compile_commands.json under the project "
            "directory!\n"
        )
        exit(-1)
    print("Step0: Cleanup finished!")
    print(
        "-----------------------------------------------\n------------------------------------\n"
    )

    clean_file(call_graph_input_file)
    clean_file(call_graph_output_file)
    clean_file(library_output_file)
    clean_file(library_output_file_with_comments)
    clean_file(user_spec_database_file)
    clean_file(bug_report_file)
    clean_file(function_prototypes_file)
    clean_file(function_prototypes_mapping)
    clean_file(indirect_call_graph_input_file)


def step1_parse_function():
    """
    1. call the clang plugin to extract the prototypes and build the call graph
    2. using `library_function_util` to supplement the library functions
    3. using `llm_parse_util` to build the analysis result of the library functions
    """
    call_clang_plugin(project_dir, "extract-funcs")


def step2_generate_spec():
    """
    parse the call graph and build the intra-procedural analysis result
    1. using call_graph_util to parse the call graph
    2. extract the leaf node (no non-library callee)
        leaf node: no callee (except the library functions)
    3. TODO merge the analysis result of the library functions
        there is a problem that we should stop at what time?
    """
    node_graph = get_node_graph()
    traverse_to_root(project_dir, node_graph=node_graph)
    markup_spec()


def delete_exist_file(file):
    if os.path.exists(file):
        os.remove(file)


def delete_exist_dir(dir_name):
    if os.path.exists(dir_name):
        shutil.rmtree(dir_name)


def remake_new_dir(dir_name):
    delete_exist_dir(dir_name)
    os.mkdir(dir_name)


def isCodeCheckerExist():
    retCode = subprocess.call("CodeChecker version", shell=True)
    if retCode == 0:
        return 1
    retCode = subprocess.call("codechecker version", shell=True)
    if retCode == 0:
        return 2
    return 0


def step3_propagate_analysis():
    """
    use CodeChecker to call the AbsValueChecker
    """
    retCode = isCodeCheckerExist()
    if retCode == 0:
        print(
            "Please make sure you have installed CodeChecker, and the command is available in current environment."
        )
        exit(-1)
    if retCode == 1:
        analyzer_cmd = "CodeChecker"
    else:
        analyzer_cmd = "codechecker"

    with open("static_analyzer.cfg", "r") as f:
        cfg_cmd = f.read().strip()

    clang_plugin_dir_17 = "/root/llvm-project-17.0.1.src/build/lib/"
    analyzer_plugin = clang_plugin_dir_17 + "StringBasedChecker.so"
    cfg_cmd += f" -Xclang -analyze -Xclang -load -Xclang {analyzer_plugin} -Xclang -analyzer-checker=security.StringBasedChecker"
    cfg_cmd += f" -Xclang -analyzer-config -Xclang security.StringBasedChecker:LibrarySpecFile=/root/llvm-project-16.0.0.src/cova/testsuites/library/library_spec_database.json"
    cfg_cmd += f" -Xclang -analyzer-config -Xclang security.StringBasedChecker:UserSpecFile=/root/llvm-project-16.0.0.src/cova/testsuites/library/user_spec_database.json"

    # print(cfg_cmd)
    analyzer_cfg = temp_dir + os.sep + "static_analyzer.cfg"
    with open(analyzer_cfg, "w") as f:
        f.write(cfg_cmd)

    import multiprocessing

    cpu_count = int(multiprocessing.cpu_count() / 3 * 2)
    compilation_json = project_dir + os.sep + "compile_commands.json"
    ctu_cache = temp_dir + os.sep + "analyze_cache"
    cmd = (
        analyzer_cmd
        + " analyze --analyzers clangsa -j{0} {1} --analyzer-config clangsa:cc-verbatim-args-file={2} "
        "-d cplusplus -d nullability -d optin -d valist -d deadcode -d security.insecureAPI.rand -d core -d unix "
        "--output {3}".format(
            cpu_count, compilation_json, analyzer_cfg, ctu_cache
        )
    )

    report_path = temp_dir + os.sep + "output/report_html"
    parser_cmd = analyzer_cmd + " parse {0} -e html -o {1}".format(
        ctu_cache, report_path
    )

    # print(cmd)
    # print(parser_cmd)

    print("\nThe bug detection phase start!\n")
    subprocess.call(cmd, shell=True)

    print("\nParsing the detection result to html report!\n")
    subprocess.call(parser_cmd, shell=True)

    html_path = temp_dir + os.sep + "output/report_html/index.html"
    cleaner = csa_report_cleaner(html_path)
    cleaner.clean()


if __name__ == "__main__":
    """
        steps are below:
        0. parse the input args to analysis and clean the previous result
        1. parse function prototypes and build the call graph
        2. parse call graph and build the intra-procedural analysis result
        3. propagate the analysis result to the call graph
        4. using the `wrapper` result to build the `CAS checker` to debug
    """
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--project_dir", type=str, help="the project directory needs to be analyzed"
    )
    args = parser.parse_args()
    project_dir = args.project_dir

    timing_file = "timing_result.json"
    timing_data = {}
    if os.path.exists(timing_file):
        try:
            with open(timing_file, "r") as f:
                timing_data = json.load(f)
        except json.JSONDecodeError:
            timing_data = {}

    project_timing = {}
    timing_data[project_dir] = project_timing

    start_time = time.time()
    step0_cleanup()
    project_timing["step0_cleanup"] = time.time() - start_time
    print(f"Step0 finished in {project_timing['step0_cleanup']:.2f} seconds.")

    start_time = time.time()
    step1_parse_function()
    project_timing["step1_parse_function"] = time.time() - start_time
    print(f"Step1 finished in {project_timing['step1_parse_function']:.2f} seconds.")

    start_time = time.time()
    step2_generate_spec()
    project_timing["step2_generate_spec"] = time.time() - start_time
    print(f"Step2 finished in {project_timing['step2_generate_spec']:.2f} seconds.")

    start_time = time.time()
    step3_propagate_analysis()
    project_timing["step3_propagate_analysis"] = time.time() - start_time
    print(f"Step3 finished in {project_timing['step3_propagate_analysis']:.2f} seconds.")

    with open(timing_file, "w") as f:
        json.dump(timing_data, f, indent=4)