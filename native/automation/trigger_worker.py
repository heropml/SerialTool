"""隔离执行用户启用的触发动作。仅从 Qt 资源载入原版纯逻辑，退出回收进程组。"""
import json
import os
import sys
import types


def load_sources(sources):
    package = types.ModuleType("automation")
    package.__path__ = []
    sys.modules["automation"] = package
    for name in ("trigger_safe", "trigger_actions"):
        module = types.ModuleType("automation." + name)
        sys.modules[module.__name__] = module
        exec(compile(sources[name], name + ".py", "exec"), module.__dict__)
        setattr(package, name, module)
    return package.trigger_actions.TriggerActionRunner()


def main():
    # 子命令只继承空设备，不能把控制通道当作输入或输出。
    channel = os.fdopen(os.dup(0), "rb")
    status = os.fdopen(os.dup(1), "w", encoding="ascii")
    with open(os.devnull, "r+b") as null:
        for fd in (0, 1, 2):
            os.dup2(null.fileno(), fd)
    runner = load_sources(json.loads(channel.readline()))
    try:
        for request in channel:
            event = json.loads(request)
            if event is None:
                break
            runner.on_trigger_hit(event)
            print(runner.dropped_actions(), file=status, flush=True)
    finally:
        runner.stop_procs()


if __name__ == "__main__":
    main()
