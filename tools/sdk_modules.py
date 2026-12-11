"""Generate static DLL module lists, using the SDK's actual compile rules.

The parent app's sdk.mk selects the host/container and toolchain. These nested
Makefiles only compile and relocatably link; namespace isolation happens after
that, before the final app is linked by sdk.mk.
"""
import os
from pathlib import Path
import shlex
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def write_changed(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists() or path.read_text() != text:
        path.write_text(text)


def source_name(unit):
    return Path(os.path.relpath(unit, ROOT)).as_posix()


def object_path(output, module, unit):
    name = str(Path(source_name(unit)).with_suffix('.o')).replace('../', '__parent__/')
    return output / 'obj' / module / name


def generate(output, modules, cross, link_flags=None):
    aggregate = ['.DEFAULT_GOAL := all', '.DELETE_ON_ERROR:',
                 '.PHONY: all ' + ' '.join(modules), 'all: ' + ' '.join(modules)]
    for module, units in modules.items():
        makefile = output / f'{module}.mk'
        extra_link = shlex.join((link_flags or {}).get(module, []))
        make = ['# Generated source/option lists; sdk.mk owns compilation.',
                '.DEFAULT_GOAL := all', '.DELETE_ON_ERROR:',
                f'SDK_DIR := {ROOT / "src/sdk"}', f'OBJ_DIR := {output / "obj" / module}',
                'BUILD_DIR := $(OBJ_DIR)', f'CROSS := {cross}',
                '# Already inside the execution context selected by the app SDK.',
                'USE_SDK_CONTAINER := 0',
                'SRCS := ' + ' '.join(source_name(p) for p, _ in units if p.suffix == '.c'),
                'SRCS_CXX := ' + ' '.join(source_name(p) for p, _ in units if p.suffix == '.cpp'),
                'include $(SDK_DIR)/sdk.mk',
                '# cmath uses include_next <math.h>; musl must follow the',
                '# compiler C++ headers without admitting newlib headers.',
                'SDK_INCLUDES = -nostdinc -I$(SDK_DIR)/include -idirafter $(MUSL_DIR)/include',
                f'$(APP_OBJS): {makefile} $(SDK_DIR)/sdk.mk',
                f'all: {output / (module + ".raw.o")}',
                f'{output / (module + ".raw.o")}: $(APP_OBJS) {makefile}',
                f'\t$(LD) $(ARCH_FLAGS) {extra_link} -nostdlib -Wl,-r -o $@ $(APP_OBJS)',
                '.PHONY: all clean', 'clean: sdk-clean',
                f'\trm -f {output / (module + ".raw.o")}']
        for unit, flags in units:
            # SDK CFLAGS are evaluated at recipe time; target-specific extras
            # preserve FreeVGUI RTTI and engine/renderer header overlays.
            variable = 'CXXFLAGS' if unit.suffix == '.cpp' else 'CFLAGS'
            make.append(f'{object_path(output, module, unit)}: {variable} := ' +
                        shlex.join(flags).replace('$', '$$').replace('#', r'\#'))
        make += ['-include $(APP_OBJS:.o=.d)', '']
        write_changed(makefile, '\n'.join(make))
        aggregate += [f'{module}:', f'\t+$(MAKE) -f {makefile} all']
    write_changed(output / 'Makefile', '\n'.join(aggregate) + '\n')


def compile_commands(output, cross):
    """Ask Make for the real SDK-expanded commands, including its defaults."""
    result = subprocess.run(['make', '-nB', '-f', str(output / 'Makefile')],
                            cwd=ROOT, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, check=True)
    commands = []
    for line in result.stdout.splitlines():
        if not line.startswith((cross + 'gcc ', cross + 'g++ ')):
            continue
        args = shlex.split(line)
        if '-c' in args:
            commands.append({'directory': str(ROOT), 'file': args[-1], 'arguments': args})
    return commands
