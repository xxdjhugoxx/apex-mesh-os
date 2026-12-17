# SPDX-License-Identifier: GPL-3.0-or-later
#
# APEX 0.4.8 (B21): LVGL 8.3 draw_border_generic() (lv_draw_sw_rect.c) creates the
# outer radius mask only when rout > 0, but its normal (no other mask) path ends with
#
#     lv_draw_mask_free_param(&mask_rout_param);
#     lv_draw_mask_remove_id(mask_rout_id);
#
# unconditionally. With rout == 0 (a square border or outline next to a rounded inner
# edge) mask_rout_param is uninitialised stack: if the garbage reads as a radius mask,
# free_param follows a garbage circle pointer (SEGV in the simulator robot,
# upgrade-v0.4.7 monkey: auroraDrawRect -> lv_draw_sw_rect -> draw_outline ->
# draw_border_generic -> lv_draw_mask_free_param). The early "other masks" path in the
# same function already checks mask_rout_id; the patch makes the last one do the same.
#
# Idempotent and fail-closed, like patch_lvgl_scroll_uaf.py. PlatformIO: pre-script
# (apex_tdeck). Simulator: web/fetch-deps.sh --patch-file.

import os
import sys

MARKER = "apex-lvgl-border-mask-patch"
OLD = """    lv_draw_mask_free_param(&mask_rin_param);
    lv_draw_mask_remove_id(mask_rin_id);
    lv_draw_mask_free_param(&mask_rout_param);
    lv_draw_mask_remove_id(mask_rout_id);
    lv_mem_buf_release(blend_dsc.mask_buf);
"""
NEW = """    lv_draw_mask_free_param(&mask_rin_param);
    lv_draw_mask_remove_id(mask_rin_id);
    if(mask_rout_id != LV_MASK_ID_INV) {   /*apex-lvgl-border-mask-patch: not initialised when rout == 0*/
        lv_draw_mask_free_param(&mask_rout_param);
        lv_draw_mask_remove_id(mask_rout_id);
    }
    lv_mem_buf_release(blend_dsc.mask_buf);
"""
REQUIRED = ("void draw_border_generic(lv_draw_ctx_t * draw_ctx, const lv_area_t * outer_area, const lv_area_t * inner_area,\n"
            "                         lv_coord_t rout, lv_coord_t rin, lv_color_t color, lv_opa_t opa, lv_blend_mode_t blend_mode)\n{")


def patch_source(source):
    if source.count(REQUIRED) != 1:
        raise RuntimeError("lv_draw_sw_rect.c draw_border_generic() not found (LVGL version drift?)")
    o, n, m = source.count(OLD), source.count(NEW), source.count(MARKER)
    if o == 0 and n == 1 and m == 1:
        return source, False
    if o != 1 or n != 0 or m != 0:
        raise RuntimeError("lv_draw_sw_rect.c border mask release does not match LVGL 8.3/8.4 (version drift?)")
    out = source.replace(OLD, NEW, 1)
    if out.count(OLD) or out.count(NEW) != 1:
        raise RuntimeError("lv_draw_sw_rect.c patch verification failed")
    return out, True


def patch_file(path):
    with open(path, encoding="utf-8") as f:
        src = f.read()
    out, changed = patch_source(src)
    if changed:
        with open(path, "w", encoding="utf-8") as f:
            f.write(out)
    return changed


def self_test():
    fixture = REQUIRED + "\n{\n" + OLD + "}\n"
    p, c = patch_source(fixture)
    assert c and MARKER in p and "if(mask_rout_id != LV_MASK_ID_INV)" in p
    p2, c2 = patch_source(p)
    assert not c2 and p2 == p
    for bad in ("void x(void) {}\n", fixture + OLD, "/* " + MARKER + " */\n" + fixture):
        try:
            patch_source(bad)
        except RuntimeError:
            pass
        else:
            raise AssertionError("must fail closed")
    print("patch_lvgl_border_mask self-test passed")


def install(penv):
    path = os.path.join(penv.subst("$PROJECT_LIBDEPS_DIR"), penv.subst("$PIOENV"),
                        "lvgl", "src", "draw", "sw", "lv_draw_sw_rect.c")

    def apply_or_error():
        if not os.path.isfile(path):
            return "LVGL patch target is missing: %s" % path
        try:
            changed = patch_file(path)
        except (OSError, RuntimeError) as e:
            return str(e)
        print("[patch_lvgl_border_mask] %s" % ("patched lv_draw_sw_rect.c" if changed else "already patched"))
        return None

    if os.path.isfile(path):
        err = apply_or_error()
        if err:
            print("[patch_lvgl_border_mask] ERROR: %s" % err)
            penv.Exit(1)
    else:
        print("[patch_lvgl_border_mask] LVGL not fetched yet - patch deferred to pre-link check")

    def verify_patched(target, source, env):
        del target, source, env
        try:
            with open(path, encoding="utf-8") as f:
                _, changed = patch_source(f.read())
            if not changed:
                return 0
        except (OSError, RuntimeError):
            pass
        err = apply_or_error()
        print("[patch_lvgl_border_mask] ERROR: %s" % (err or "LVGL was patched after compilation; re-run `pio run`"))
        return 1

    penv.AddPreAction("$BUILD_DIR/${PROGNAME}.elf", verify_patched)


try:
    Import("env")  # noqa: F821 - provided by PlatformIO/SCons
except NameError:
    env = None

if env is not None:
    install(env)

if env is None and __name__ == "__main__":
    if len(sys.argv) == 2 and sys.argv[1] == "--self-test":
        self_test()
    elif len(sys.argv) == 3 and sys.argv[1] == "--patch-file":
        print("[patch_lvgl_border_mask] %s" % ("patched" if patch_file(sys.argv[2]) else "already patched"))
    else:
        sys.exit("usage: patch_lvgl_border_mask.py --self-test | --patch-file <lv_draw_sw_rect.c>")
