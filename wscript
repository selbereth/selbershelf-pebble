#
# This file is the default set of rules to compile a Pebble application.
#
# Feel free to customize this to your needs.
#
import json
import os
import os.path

top = '.'
out = 'build'

COUNTER_FILE = '.build-counter'   # git-ignored, one number: the debug build counter


def build_label(ctx):
    """
    The text of the menu's last row, from package.json and the build counter.
    A debug build (the default) bumps the counter and gives "1.0.0.42" (version, then the counter).
    A release build (SELBERSHELF_RELEASE=1) leaves the counter alone and gives "1.0.0".
    Called once per `pebble build`, so every target platform gets the same number.
    """
    root = ctx.path.abspath()
    with open(os.path.join(root, 'package.json')) as f:
        version = json.load(f)['version']
    if os.environ.get('SELBERSHELF_RELEASE') == '1':
        return version
    counter_path = os.path.join(root, COUNTER_FILE)
    try:
        with open(counter_path) as f:
            count = int(f.read().strip() or 0)
    except (OSError, ValueError):
        count = 0
    count += 1
    with open(counter_path, 'w') as f:
        f.write('{}\n'.format(count))
    return '{}.{}'.format(version, count)


def options(ctx):
    ctx.load('pebble_sdk')


def configure(ctx):
    """
    This method is used to configure your build. ctx.load(`pebble_sdk`) automatically configures
    a build for each valid platform in `targetPlatforms`.
    """
    ctx.load('pebble_sdk')


def build(ctx):
    ctx.load('pebble_sdk')

    label = build_label(ctx)
    binaries = []

    cached_env = ctx.env
    for platform in ctx.env.TARGET_PLATFORMS:
        ctx.env = ctx.all_envs[platform]
        ctx.env.append_value('DEFINES', 'SELBERSHELF_VERSION_LABEL="{}"'.format(label))
        ctx.set_group(ctx.env.PLATFORM_NAME)
        app_elf = '{}/pebble-app.elf'.format(ctx.env.BUILD_DIR)
        ctx.pbl_build(source=ctx.path.ant_glob('src/c/**/*.c'), target=app_elf, bin_type='app')

        binaries.append({'platform': platform, 'app_elf': app_elf})
    ctx.env = cached_env

    ctx.set_group('bundle')
    ctx.pbl_bundle(binaries=binaries)
