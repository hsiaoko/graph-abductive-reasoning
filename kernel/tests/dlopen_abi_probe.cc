// 插件 ABI 守卫的探针程序。
//
// 用法：dlopen_abi_probe <plugin.so>
//   成功加载 → 打印 "OK"，退出码 0
//   被拒绝   → 打印 "REJECTED\t<error>"，退出码 0（拒绝是**预期行为**，
//              不是探针失败；判定由调用方按输出文本做）
//   探针自身出错（如文件不存在）→ 退出码非 0
//
// 为什么单独一个程序而不是塞进某个单测：守卫要验的是 dlopen + dlsym 的
// **真实**行为，而 .so 必须由编译器现场产出。单测里嵌编译命令会把构建系统
// 耦合进测试，放到契约脚本里更合适（那里本来就在编译东西）。
//
// 关键点是 Create() 的核对发生在**任何虚函数调用之前**：vtable 错位时连
// identity() 都不能调（那本身就是虚调用），所以守卫只能靠 dlsym 一个纯 C
// 符号。Identity::kernel_abi_version 字段不能替代它——读那个字段要先经过
// 可能已经错位的 vtable。
#include <cstdio>
#include <string>

#include "rsi/kernel/dlopen_solver.h"

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "用法：%s <plugin.so>\n", argv[0]);
    return 2;
  }
  rsi::kernel::DlopenSolverFactory factory(argv[1]);
  std::string error;
  auto solver = factory.Create("", &error);
  if (solver == nullptr) {
    std::printf("REJECTED\t%s\n", error.c_str());
    return 0;
  }
  std::printf("OK\t%s\n", factory.loaded_version().c_str());
  return 0;
}
