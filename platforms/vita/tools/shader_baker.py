"""Compiles the shaders of the game on a PC, for make_package.py."""
import hashlib
import multiprocessing
import os
from concurrent.futures import ProcessPoolExecutor, as_completed
from concurrent.futures.process import BrokenProcessPool
from pathlib import Path

from console_compiler import OPTIONS, CompilerProblem, ConsoleCompiler, ShaderProblem

PROGRAM_START = b"GXP\0"
worker_compiler = None  # each worker process has its own


def read_texts(data):
    """The shaders.cg of a package, see shadertext/main.cpp: the text of each shader by its name."""
    texts, at = {}, 0
    while at < len(data):
        line_end = data.index(b"\n", at)
        name, size = data[at:line_end].decode().split()
        at = line_end + 1 + int(size)
        texts[name] = data[line_end + 1:at]
    return texts


def start_worker(module):
    global worker_compiler
    worker_compiler = ConsoleCompiler(module)


def compile_shader(name, text):
    program = worker_compiler.compile(text, name.endswith(".frag"))
    if not program.startswith(PROGRAM_START):
        raise ShaderProblem("The result is no shader program")
    return program


def bake(texts, module, folder, progress):
    """
    Compiles the texts with libshacccg.suprx of a console. What it made before is in the folder and does not take time
    again. Gives the file of each shader, and says why for those that have none.
    """
    print(f"Shader compiler: {ConsoleCompiler(module).version}")
    maker = hashlib.sha256(Path(module).read_bytes() + repr(OPTIONS).encode()).hexdigest()[:16]
    folder = folder / maker
    folder.mkdir(parents=True, exist_ok=True)
    files = {name: folder / f"{name}.gxp" for name in texts}
    # The long ones first, so that no core has one left at the end when the others are done.
    missing = sorted((name for name in texts if not files[name].exists()), key=lambda name: -len(texts[name]))
    problems = {}
    progress(0 if missing else 100)
    if not missing:
        return files, problems

    # Each process loads the module once. "spawn" is the one way to start them that all systems have.
    pool = ProcessPoolExecutor(min(os.cpu_count() or 1, len(missing), 32), multiprocessing.get_context("spawn"),
                               start_worker, (module,))
    try:
        jobs = {pool.submit(compile_shader, name, texts[name]): name for name in missing}
        for number, job in enumerate(as_completed(jobs), 1):
            name = jobs[job]
            try:
                program = job.result()
                unfinished = files[name].with_suffix(".part")
                unfinished.write_bytes(program)
                unfinished.replace(files[name])
            except ShaderProblem as problem:
                problems[name] = str(problem)
                del files[name]
            progress(number * 100 // len(jobs))
    except BrokenProcessPool:
        raise CompilerProblem("The shader compiler ended early. Is there enough free memory?") from None
    finally:
        pool.shutdown(cancel_futures=True)
    return files, problems
