# DobbyHook

**Android 原生 hook 框架**，仅支持 **ARM64**。

- 内联 hook：改写函数入口，支持链式叠加
- 指令插桩：在指定指令位置插入回调，读取或修改寄存器上下文
- GOT/PLT hook：改写目标模块的导入函数指针，重定向相关调用
- 系统库符号解析：基于 xDL，突破高版本 Android 符号表裁剪/压缩（如 libart.so）
- ARM64 BTI 兼容：运行时生成的间接跳转目标均注入 bti c landing pad，Android 13+ 启用 BTI 的进程不触发 SIGILL
- 16 KB 页面兼容：通过 sysconf(_SC_PAGESIZE) 动态获取，适配 Android 15+

## 致谢

1. [Dobby](https://github.com/jmpews/Dobby)
2. [frida-gum](https://github.com/frida/frida-gum)
3. [minhook](https://github.com/TsudaKageyu/minhook)
4. [substrate](https://github.com/jevinskie/substrate)
5. [v8](https://github.com/v8/v8)
6. [dart](https://github.com/dart-lang/sdk)
7. [VIXL](https://github.com/Linaro/vixl)
8. [xDL](https://github.com/hexhacking/xDL)
9. [YukiPLT](https://github.com/Rouyashiki/YukiPLT)
10. [plog](https://github.com/SergiusTheBest/plog)
11. [xHook](https://github.com/iqiyi/xHook)
