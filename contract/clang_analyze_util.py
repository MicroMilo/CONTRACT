import os
import json
import subprocess
import multiprocessing
from config import clang_plugin_dir, call_graph_input_file, call_graph_output_file, library_output_file, indirect_call_graph_input_file, library_spec_database_file, user_spec_database_file, bug_report_file, function_prototypes_mapping, function_prototypes_file


def shell(cmd):
    os.system(cmd)
    # print("========================== command in shell:")
    # print(cmd)


def dir_shell(dir, cmd):
    os.chdir(dir)
    # print("========================== command in dir_shell:")
    # print(cmd)
    result = subprocess.run(cmd, shell=True, capture_output=True, text=True)
    return result.stdout


def format_clang_command(plugin, plugin_name, *plugin_args):
    """
        util method to help format the command line for clang
        - the last ' ' is for the source file
    """
    arg_list = ["/root/llvm-project-16.0.0.src/build/bin/clang -fsyntax-only -Xclang -load -Xclang",
                plugin, "-Xclang -plugin -Xclang", plugin_name]
    for arg in plugin_args:
        arg_list.append("-Xclang -plugin-arg-" + plugin_name)
        arg_list.append("-Xclang")
        arg_list.append(arg)
    cmd = " ".join(arg_list) + " "
    return cmd


def run_clang_command(plugin_name, compile_database_file, file_name_need_analyze=None, function_name_need_analyze=None):
    """
        run the clang command:
        - extract-function: extract the function prototypes and build call graph from the source code
        - abstract-analysis: build the abstract analysis result from the call graph

        FIXME
        - we need to test the function, `file` part may need some exception handler
    """
    # print("hihihihi, i wll running clang command")

    with open(compile_database_file, "r") as f:
        compile_commands = json.load(f)
    if file_name_need_analyze is None:
        next_step_TU = compile_commands
    else:
        next_step_TU = []
        for TU in compile_commands:
            file = TU["file"]
            if file in file_name_need_analyze:
                next_step_TU.append(TU)
                break

    # print("========================== next_step_TU:")
    # print(next_step_TU) 

    is_verbos = False
    should_match_file = file_name_need_analyze is not None
    pool = multiprocessing.Pool(multiprocessing.cpu_count())
    for i, command in enumerate(compile_commands):
        if should_match_file:
            file = command["file"]
            if file != file_name_need_analyze:
                continue

        compile_config_cmd = " ".join(command["command"].split(" ")[1:])
        if plugin_name == "extract-funcs":
            clang_config_cmd = format_clang_command(clang_plugin_dir + "ExtractFunctionPrototypes.so", "extract-funcs",
                                                    call_graph_input_file, indirect_call_graph_input_file,
                                                    library_output_file,
                                                    call_graph_output_file, function_prototypes_file)
        elif plugin_name == "cfg-traversal":
            is_verbos = True
            clang_config_cmd = format_clang_command(clang_plugin_dir + "spec_gen.so", "cfg-traversal",
                                                    library_spec_database_file, user_spec_database_file,
                                                    function_name_need_analyze, bug_report_file, function_prototypes_mapping)
        else:
            raise ValueError("Invalid plugin name: " + plugin_name)

        clang_cmd = clang_config_cmd + " " + compile_config_cmd
        compile_dir = command["directory"]

        if file_name_need_analyze is not None:
            # print("Processing file:", file_name_need_analyze)
            pass
        if function_name_need_analyze is not None:
            # print("Processing function:", function_name_need_analyze)
            pass

        # print("running command:")
        # print(clang_cmd)

        result = pool.apply_async(dir_shell, (compile_dir, clang_cmd))
        output = result.get()
        if is_verbos:
            # print("========================== output:")
            # print(output)
            pass
        if should_match_file:
            break

    pool.close()
    pool.join()
    # print("========================== pool.join()")


def call_clang_plugin(project_dir, plugin_name, file_name_need_analyze=None, function_name_need_analyze=None):
    # print("========================== call_clang_plugin args:")
    # print(project_dir, plugin_name, file_name_need_analyze, function_name_need_analyze)

    compile_database_file = os.path.join(project_dir, "compile_commands.json")
    run_clang_command(plugin_name, compile_database_file, file_name_need_analyze, function_name_need_analyze)