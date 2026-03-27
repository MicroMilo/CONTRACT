# Clang plugins and analyzers

This folder stores source code for CONTRACT self-developed plugins/checker.

## CONTRACT plugin set

- LLVM16 plugins:
  - `ExtractFunction` -> `ExtractFunctionPrototypes.so`
  - `SpecGeneration` -> `spec_gen.so`
- LLVM17 checker:
  - `SpecDetection` -> `StringBasedChecker.so`

Packaged artifacts are in `../plugins`.

## Manually building Clang plugins

First, check out LLVM/Clang source and complete standard configure/build setup.

### LLVM16 plugins

Three steps:

1. Place plugin source directories in `clang/examples/`:
   - `ExtractFunction`
   - `SpecGeneration`
2. Add to `clang/examples/CMakeLists.txt`:

```cmake
add_subdirectory(ExtractFunction)
add_subdirectory(SpecGeneration)
```

3. In LLVM16 build directory, run:

```bash
ninja ExtractFunctionPrototypes
ninja spec_gen
```

Then corresponding `.so` files are generated under `<llvm16_build>/lib`.

### LLVM17 checker

Three steps:

1. Place `SpecDetection` in `clang/examples/`.
2. Add to `clang/examples/CMakeLists.txt`:

```cmake
add_subdirectory(SpecDetection)
```

3. In LLVM17 build directory, run:

```bash
ninja StringBasedChecker
```

`StringBasedChecker.so` is generated under `<llvm17_build>/lib`.