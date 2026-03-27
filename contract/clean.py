#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
扫描 library_spec_database.json 文件，删除只包含 MemoryStatus 的 resultBlock
"""

import json
import os
from typing import Dict, List, Any, Tuple


def has_only_memory_status(effect: Dict[str, Any]) -> bool:
    """
    检查 effect 是否只包含 MemoryStatus 维度的断言
    
    Args:
        effect: resultBlock 中的 effect 对象
        
    Returns:
        bool: 如果只包含 MemoryStatus 返回 True，否则返回 False
    """
    if not effect:
        return False
    
    # 遍历 effect 中的所有键（如 retVal, arg0, arg1 等）
    for key, value in effect.items():
        if isinstance(value, dict) and 'assertions' in value:
            assertions = value['assertions']
            if not assertions:
                continue
                
            # 检查所有断言
            for assertion in assertions:
                if assertion.get('dimension') != 'MemoryStatus':
                    return False
    
    # 如果所有断言都是 MemoryStatus，返回 True
    return True


def clean_result_blocks(data: List[Dict[str, Any]]) -> Tuple[List[Dict[str, Any]], int]:
    """
    清理只包含 MemoryStatus 的 resultBlock
    
    Args:
        data: JSON 数据列表
        
    Returns:
        tuple: (清理后的数据, 删除的 resultBlock 数量)
    """
    removed_count = 0
    
    for func_spec in data:
        if 'results' not in func_spec:
            continue
            
        original_results = func_spec['results']
        filtered_results = []
        
        for result_block in original_results:
            if 'effect' in result_block and has_only_memory_status(result_block['effect']):
                removed_count += 1
                # print(f"删除函数 '{func_spec.get('name', 'unknown')}' 中的 resultBlock (id: {result_block.get('id', 'unknown')})")
            else:
                filtered_results.append(result_block)
        
        func_spec['results'] = filtered_results
    
    return data, removed_count


def clean_library_spec_database():
    """主函数"""
    # 文件路径
    json_file_path = "/root/llvm-project-16.0.0.src/cova/testsuites/library/library_spec_database.json"
    backup_file_path = json_file_path + ".backup"
    
    # 检查文件是否存在
    if not os.path.exists(json_file_path):
        # print(f"错误: 文件 {json_file_path} 不存在")
        return
    
    try:
        # 读取 JSON 文件
        # print(f"正在读取文件: {json_file_path}")
        with open(json_file_path, 'r', encoding='utf-8') as f:
            data = json.load(f)

        # print(f"成功读取 {len(data)} 个函数规范")
        
        # 创建备份
        # print(f"创建备份文件: {backup_file_path}")
        with open(backup_file_path, 'w', encoding='utf-8') as f:
            json.dump(data, f, indent=4, ensure_ascii=False)

        # 清理 resultBlock
        # print("开始清理只包含 MemoryStatus 的 resultBlock...")
        cleaned_data, removed_count = clean_result_blocks(data)
        
        # 保存清理后的文件
        if removed_count > 0:
            # print(f"保存清理后的文件...")
            with open(json_file_path, 'w', encoding='utf-8') as f:
                json.dump(cleaned_data, f, indent=4, ensure_ascii=False)

            # print(f"✅ 清理完成！共删除了 {removed_count} 个只包含 MemoryStatus 的 resultBlock")
        else:
            # print("✅ 没有找到需要删除的 resultBlock")
            pass

    except json.JSONDecodeError as e:
        # print(f"错误: JSON 文件格式错误 - {e}")
        pass
    except Exception as e:
        # print(f"错误: {e}")
        pass


if __name__ == "__main__":
    clean_library_spec_database()
