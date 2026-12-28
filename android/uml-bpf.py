"""Build the UML variant of the pinned Linux arm64 networking JIT, not the EL1 backend."""
import hashlib
from pathlib import Path


source = Path("linux/arch/arm64/net/bpf_jit_comp.c").read_bytes()
if hashlib.sha256(source).hexdigest() != "c45345950db9c6d08aa7ceed87b584856427c13642ec8e1c30c25abb612fe43f":
    raise SystemExit("ARM64 BPF compiler changed; review UML adaptations before updating")
text = source.decode()


def replace(start, end, replacement=""):
    global text
    first = text.index(start)
    last = text.index(end, first + len(start))
    text = text[:first] + replacement + text[last:]


# UML is an ordinary process. No privileged sysregs, firmware calls, EL1
# exception fixups or kernel text patching. Retain the generic BPF defaults
# for features not supported here, including non-inlined CPU/task helpers.
replace("#include <linux/arm-smccc.h>", "#include <linux/bitfield.h>")
replace("#include <asm/asm-extable.h>", "#include <asm/byteorder.h>")
replace("#include <asm/set_memory.h>", "#define TMP_REG_1", '#include "../net/bpf_jit.h"\n\n')
replace("static void emit_percpu_ptr", "#define BTI_INSNS")
replace("\tconst u8 priv_sp = bpf2a64[PRIVATE_SP];", "\tint cur_offset;")
replace("\t\tif (ctx->priv_sp_used) {", "\n\t}\n\n\t/* Set up function call stack",
        "\t\temit(A64_MOV(1, fp, A64_SP), ctx);")
replace("static int emit_lse_atomic", "static int emit_ll_sc_atomic")
replace("\t\telse if (cpus_have_cap(ARM64_HAS_LSE_ATOMICS))", "\t\telse\n")
replace("/* Clobbers BPF registers 1-4", "static void build_epilogue")
replace("\tif (was_classic)\n\t\tbuild_bhb_mitigation", "\t/* Restore FP/LR")
replace("/*\n * Metadata encoding for exception handling", "static const u8 stack_arg_reg", """
static int add_exception_handler(const struct bpf_insn *insn, struct jit_ctx *ctx, int dst_reg)
{
	switch (BPF_MODE(insn->code)) {
	case BPF_PROBE_MEM:
	case BPF_PROBE_MEMSX:
	case BPF_PROBE_MEM32:
	case BPF_PROBE_MEM32SX:
	case BPF_PROBE_ATOMIC:
		return -EOPNOTSUPP;
	default:
		return 0;
	}
}

""")
replace("\t\t} else if (insn_is_mov_percpu_addr(insn))", "\t\tswitch (insn->off)", """\
		} else if (insn_is_mov_percpu_addr(insn)) {
			return -EOPNOTSUPP;
		}
""")
replace("\t\tu32 cpu_offset;", "\t\tret = bpf_jit_get_func_addr")
replace("\t\tif (alternative_has_cap_likely(ARM64_HAS_SB))", "\t\tbreak;",
        "\t\temit(A64_DSB_NSH, ctx);\n\t\temit(A64_ISB, ctx);\n")
replace("\tif (!prog->jit_requested)", "\tjit_data = prog->aux->jit_data;", """\
	if (!prog->jit_requested || was_classic || prog->aux->num_exentries ||
	    prog->aux->jits_use_priv_stack || prog->aux->arena || prog->aux->exception_cb)
		return prog;

""")
replace("\textable_align = __alignof__", "\t/* Now we know the maximum image size.", """\
	extable_align = sizeof(u64);
	extable_size = 0;

""")
replace("bool bpf_jit_supports_private_stack", "void *bpf_arch_text_copy")
replace("u64 bpf_jit_alloc_exec_limit", "void bpf_jit_free(")

# Host addresses have zero upper bits, not native arm64 kernel sign extension.
# Keep the same three-instruction length on every pass, including forward calls.
replace("/*\n * Kernel addresses in the vmalloc space", "static inline void emit_addr_mov_i64")
text = text.replace("A64_MOVN(1, reg, ~tmp & 0xffff, shift)", "A64_MOVZ(1, reg, tmp & 0xffff, shift)")
replace("\tif (!aarch64_insn_set", "\treturn 0;", """\
	jit_fill_hole(dst, len);
	__builtin___clear_cache(dst, (char *)dst + len);
""")

out = Path("linux/arch/arm64/um/bpf_jit.c")
if not out.exists() or out.read_text() != text:
    out.write_text(text)
