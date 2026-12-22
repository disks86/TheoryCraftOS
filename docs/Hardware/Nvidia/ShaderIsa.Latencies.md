# NVIDIA shader ISA: Instruction latency tables for Turing and later

These tables give the minimum issue distance (in cycles) between a pair of dependent instructions, as NAK uses them to
fill the stall-count and scoreboard fields of the control bits (see
[ShaderIsa.md](ShaderIsa.md#66-dependency-tracking-and-scoreboards)). Each instruction is first put into a latency
category (the `op_category` tables); the read-after-write (RAW), write-after-write (WAW) and write-after-read (WAR) tables then
give the distance for a pair of categories. Separate tables exist for GPRs, predicates, uniform GPRs and uniform predicates.
A category listed as needing scoreboards is variable-latency: the writer signals a scoreboard and the consumer waits on it,
and the table value is only the extra issue distance. Where a value is written `pred(has_pred, a, b)`, the distance is b,
or a+b when the first instruction is predicated. Values marked "not allowed" are combinations that cannot occur.

The SM 7.5 tables come from NVIDIA-provided data for Turing; the SM 8.x tables cover Ampere and Ada; Blackwell uses the
SM 10.0 (B100) matrices. Because the consumer chips (SM 12.x) need longer distances, NAK pads every Blackwell lookup (it does
not distinguish SM 10.x from 12.x here): a GPR RAW distance gets `max(adjust(writer), adjust(reader), 1)` added, a GPR WAR or
WAW distance gets `max(adjust(a), adjust(b))` added, where adjust is 9 for the Hmma category, 7 for Imma and 0 otherwise, and
uniform-GPR, predicate and uniform-predicate RAW distances get 1 added. The HMMA/IMMA values were derived by Mesa developers
from RAW distances in disassembled NVIDIA-compiled SM 12.x code; NAK applies them to WAR/WAW as a precaution, and the check is listed under "Needs a hardware test" in
[ShaderIsa.md](ShaderIsa.md#19-open-gaps). Volta (SM 7.0) and Hopper use simpler fixed rules described in the main document,
which also gives the published measured Volta latencies (section 6.6).

In the generated matrices below, a cell's row is the category of the second instruction and its column that of the first; the
row order is that of the header row (the first cell of each row only repeats the name).

## Turing (SM 7.5)

### RegLatencySM75::op_category

| Case | Value |
|---|---|
| op = IMad(_) \| IMul(_) | IMADLo |
| op = IMad64(_), as reader of source 0 or 1 | IMADWideAB |
| op = IMad64(_), as reader of source 2 | IMADWideLower |
| op = IMad64(_), as reader of any other source | not allowed |
| op = IMad64(_), as writer | IMADWideUpper |
| op = PopC(_) | Decoupled |
| op = IAdd3(_) \| IAdd3X(_) | CoupledAlu |
| op = BMsk(_) | CoupledAlu |
| op = Sgxt(_) | CoupledAlu |
| op = Lop3(_) | CoupledAlu |
| op = Flo(_) | Decoupled |
| op = ISetP(_) | CoupledAlu |
| op = IAbs(_) | CoupledAlu |
| op = Lea(_) | CoupledAlu |
| op = LeaX(_) | CoupledAlu |
| op = IMnMx(_) | CoupledAlu |
| op = I2I(_) | CoupledAlu |
| op = Shf(_) | CoupledAlu |
| op = FFma(_) | CoupledFMA |
| op = FAdd(_) | CoupledFMA |
| op = FMul(_) | CoupledFMA |
| op = FMnMx(_) | CoupledAlu |
| op = FSwzAdd(_) | CoupledFMA |
| op = FSet(_) | CoupledAlu |
| op = FSetP(_) | CoupledAlu |
| op = DAdd(_) \| DFma(_) \| DMul(_) \| DSetP(_) | RedirectedFP64 |
| op = DMnMx(_) | RedirectedFP64 |
| op = HAdd2(_) \| HFma2(_) \| HMul2(_) \| HSet2(_) \| HSetP2(_) | RedirectedFP16 |
| op = HMnMx2(_) | RedirectedFP16 |
| op = Hmma(h); (h.mat_size, h.dst_type) = (M16N8K8, _) | RedirectedHMMA_1688 |
| op = Hmma(h); (h.mat_size, h.dst_type) = (M16N8K16, _) | RedirectedHMMA_16816 |
| op = Hmma(h); (h.mat_size, h.dst_type) = _ | not allowed |
| op = Ipa(_) | Decoupled |
| op = MuFu(_) | Decoupled |
| op = F2F(_) | Decoupled |
| op = F2FP(_) | CoupledAlu |
| op = F2I(_) | Decoupled |
| op = I2F(_) | Decoupled |
| op = FRnd(_) | Decoupled |
| op = AL2P(_) | Decoupled |
| op = Mov(_) | CoupledAlu |
| op = Movm(_) | Decoupled |
| op = Sel(_) | CoupledAlu |
| op = BRev(_) | Decoupled |
| op = PLop3(_) | CoupledAlu |
| op = Prmt(_) | CoupledAlu |
| op = Nop(_) | CoupledDisp |
| op = Vote(_) | CoupledDisp |
| op = Match(_) | Decoupled |
| op = S2R(_) | Decoupled |
| op = R2UR(_), as reader | Decoupled (not allowed as GPR writer) |
| op = CS2R(cs2r) | if cs2r.dst.comps() == 2 { CoupledDisp64 } else { CoupledAlu } |
| op = BMov(bmov); bmov.dst = Reg(reg) | if reg.is_gpr() { BMov } else { Decoupled } |
| op = BMov(bmov); bmov.dst = _ | Decoupled |
| op = Bar(_) | Decoupled |
| op = Imma(_) | IMMA(op_reg_idx) |
| op = IDp4(_) | CoupledFMA |
| op = BClear(_) | Decoupled |
| op = Bra(_) | Decoupled |
| op = BSSy(_) | Decoupled |
| op = Kill(_) | Decoupled |
| op = Exit(_) | Decoupled |
| op = BSync(_) | Decoupled |
| op = Tex(_) | Decoupled |
| op = Tld(_) | Decoupled |
| op = Tld4(_) | Decoupled |
| op = Tmml(_) | Decoupled |
| op = Txd(_) | Decoupled |
| op = Txq(_) | Decoupled |
| op = Ldc(_) \| Ldcg(_) | Decoupled |
| op = ALd(_) | Decoupled |
| op = ASt(_) | Decoupled |
| op = Out(_) | Decoupled |
| op = OutFinal(_) | Decoupled |
| op = Ld(_) | Decoupled |
| op = St(_) | Decoupled |
| op = Atom(_) | Decoupled |
| op = CCtl(_) | DecoupledOther |
| op = MemBar(_) | Decoupled |
| op = SuLd(_) | Decoupled |
| op = SuSt(_) | Decoupled |
| op = SuAtom(_) | Decoupled |
| op = PixLd(_) | Decoupled |
| op = Isberd(_) | Decoupled |
| op = Isbewr(_) | Decoupled |
| op = LdTram(_) | Decoupled |
| op = Shfl(_) | Decoupled |
| op = Ldsm(_) | Decoupled |
| op = Nanosleep(_) | Decoupled |
| op = TtuOpen(_) \| TtuGo(_) \| TtuLd(_) \| TtuSt(_) | Decoupled |
| op = TtuMacroFuse(_) | CoupledAlu |
| op = x | not allowed |

### RegLatencySM75::read_after_write

| Case | Value |
|---|---|
| writer = IMADWideAB \| DecoupledOther | not allowed |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = CoupledDisp64 | 6 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = CoupledAlu \| CoupledDisp | 4 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = CoupledFMA \| IMADLo | 5 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = IMADWideLower | 3 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = IMADWideUpper | 5 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = RedirectedFP64 | 9 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = RedirectedFP16 | 8 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = RedirectedHMMA_1688 | 14 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = RedirectedHMMA_16816 | 22 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = IMMA(_) | 10 |
| reader = CoupledDisp64 \| CoupledDisp \| CoupledAlu; writer = _ | 1 |
| reader = CoupledFMA \| IMADLo; writer = CoupledDisp64 | 6 |
| reader = CoupledFMA \| IMADLo; writer = CoupledAlu \| CoupledDisp | 5 |
| reader = CoupledFMA \| IMADLo; writer = CoupledFMA \| IMADLo | 4 |
| reader = CoupledFMA \| IMADLo; writer = IMADWideLower | 2 |
| reader = CoupledFMA \| IMADLo; writer = IMADWideUpper | 4 |
| reader = CoupledFMA \| IMADLo; writer = RedirectedFP64 | 9 |
| reader = CoupledFMA \| IMADLo; writer = RedirectedFP16 | 8 |
| reader = CoupledFMA \| IMADLo; writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = CoupledFMA \| IMADLo; writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = CoupledFMA \| IMADLo; writer = RedirectedHMMA_1688 | 14 |
| reader = CoupledFMA \| IMADLo; writer = RedirectedHMMA_16816 | 22 |
| reader = CoupledFMA \| IMADLo; writer = IMMA(_) | 10 |
| reader = CoupledFMA \| IMADLo; writer = _ | 1 |
| reader = IMADWideAB; writer = CoupledDisp64 | 6 |
| reader = IMADWideAB; writer = CoupledAlu \| CoupledDisp | 5 |
| reader = IMADWideAB; writer = CoupledFMA \| IMADLo | 4 |
| reader = IMADWideAB; writer = IMADWideLower | 4 |
| reader = IMADWideAB; writer = IMADWideUpper | 6 |
| reader = IMADWideAB; writer = RedirectedFP64 | 9 |
| reader = IMADWideAB; writer = RedirectedFP16 | 8 |
| reader = IMADWideAB; writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = IMADWideAB; writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = IMADWideAB; writer = RedirectedHMMA_1688 | 14 |
| reader = IMADWideAB; writer = RedirectedHMMA_16816 | 22 |
| reader = IMADWideAB; writer = IMMA(_) | 10 |
| reader = IMADWideAB; writer = _ | 1 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = CoupledDisp64 | 6 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = CoupledAlu \| CoupledDisp | 5 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = CoupledFMA \| IMADLo | 4 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = IMADWideLower | 2 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = IMADWideUpper | 2 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = RedirectedFP64 | 9 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = RedirectedFP16 | 8 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = RedirectedHMMA_1688 | 14 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = RedirectedHMMA_16816 | 22 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = IMMA(_) | 10 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideLower; writer = _ | 1 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = CoupledDisp64 | 4 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = CoupledAlu \| CoupledDisp | 3 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = CoupledFMA \| IMADLo | 2 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = IMADWideLower | 2 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = IMADWideUpper | 2 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = RedirectedFP64 | 7 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = RedirectedFP16 | 6 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = RedirectedHMMA_884_F16(_) | 11 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = RedirectedHMMA_884_F32(_) | 8 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = RedirectedHMMA_1688 | 12 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = RedirectedHMMA_16816 | 20 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = IMMA(_) | 8 |
| reader = IMADWideLower \| IMADWideUpper; reader = IMADWideUpper; writer = _ | 1 |
| reader = IMADWideLower \| IMADWideUpper; reader = _ | not allowed |
| reader = RedirectedFP64; writer = CoupledDisp64 | 6 |
| reader = RedirectedFP64; writer = CoupledAlu \| CoupledDisp | 6 |
| reader = RedirectedFP64; writer = CoupledFMA \| IMADLo | 6 |
| reader = RedirectedFP64; writer = IMADWideLower | 6 |
| reader = RedirectedFP64; writer = IMADWideUpper | 6 |
| reader = RedirectedFP64; writer = RedirectedFP64 | 8 |
| reader = RedirectedFP64; writer = RedirectedFP16 | 8 |
| reader = RedirectedFP64; writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = RedirectedFP64; writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = RedirectedFP64; writer = RedirectedHMMA_1688 | 14 |
| reader = RedirectedFP64; writer = RedirectedHMMA_16816 | 22 |
| reader = RedirectedFP64; writer = IMMA(_) | 10 |
| reader = RedirectedFP64; writer = _ | 1 |
| reader = RedirectedFP16; writer = CoupledDisp64 | 6 |
| reader = RedirectedFP16; writer = CoupledAlu \| CoupledDisp | 6 |
| reader = RedirectedFP16; writer = CoupledFMA \| IMADLo | 6 |
| reader = RedirectedFP16; writer = IMADWideLower | 6 |
| reader = RedirectedFP16; writer = IMADWideUpper | 6 |
| reader = RedirectedFP16; writer = RedirectedFP64 | 9 |
| reader = RedirectedFP16; writer = RedirectedFP16 | 6 |
| reader = RedirectedFP16; writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = RedirectedFP16; writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = RedirectedFP16; writer = RedirectedHMMA_1688 | 14 |
| reader = RedirectedFP16; writer = RedirectedHMMA_16816 | 22 |
| reader = RedirectedFP16; writer = IMMA(_) | 10 |
| reader = RedirectedFP16; writer = _ | 1 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = CoupledDisp64 | 6 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = CoupledAlu \| CoupledDisp | 6 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = CoupledFMA \| IMADLo | 6 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = IMADWideLower | 6 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = IMADWideUpper | 6 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = RedirectedFP64 | 9 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = RedirectedFP16 | 8 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = RedirectedHMMA_884_F16(_) if read_idx == 2 | 4 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = RedirectedHMMA_1688 | 14 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = RedirectedHMMA_16816 | 22 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = IMMA(_) | 10 |
| reader = RedirectedHMMA_884_F16(read_idx); writer = _ | 1 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = CoupledDisp64 | 6 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = CoupledAlu \| CoupledDisp | 6 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = CoupledFMA \| IMADLo | 6 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = IMADWideLower | 6 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = IMADWideUpper | 6 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = RedirectedFP64 | 9 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = RedirectedFP16 | 8 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = RedirectedHMMA_884_F32(_) if read_idx == 2 | 4 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = RedirectedHMMA_1688 | 14 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = RedirectedHMMA_16816 | 22 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = IMMA(_) | 10 |
| reader = RedirectedHMMA_884_F32(read_idx); writer = _ | 1 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = CoupledDisp64 | 6 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = CoupledAlu \| CoupledDisp | 6 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = CoupledFMA \| IMADLo | 6 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = IMADWideLower | 6 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = IMADWideUpper | 6 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = RedirectedFP64 | 9 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = RedirectedFP16 | 8 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = RedirectedHMMA_1688 | 14 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = RedirectedHMMA_16816 | 22 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = IMMA(_) | 10 |
| reader = RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| Decoupled; writer = _ | 1 |
| reader = IMMA(read_idx); writer = CoupledDisp64 | 8 |
| reader = IMMA(read_idx); writer = CoupledAlu \| CoupledDisp | 8 |
| reader = IMMA(read_idx); writer = CoupledFMA \| IMADLo | 8 |
| reader = IMMA(read_idx); writer = IMADWideLower | 8 |
| reader = IMMA(read_idx); writer = IMADWideUpper | 8 |
| reader = IMMA(read_idx); writer = RedirectedFP64 | 9 |
| reader = IMMA(read_idx); writer = RedirectedFP16 | 8 |
| reader = IMMA(read_idx); writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = IMMA(read_idx); writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = IMMA(read_idx); writer = RedirectedHMMA_1688 | 14 |
| reader = IMMA(read_idx); writer = RedirectedHMMA_16816 | 22 |
| reader = IMMA(read_idx); writer = IMMA(_) if read_idx == 2 | 4 |
| reader = IMMA(read_idx); writer = IMMA(_) | 10 |
| reader = IMMA(read_idx); writer = _ | 1 |
| reader = DecoupledOther; writer = CoupledDisp64 | 8 |
| reader = DecoupledOther; writer = CoupledAlu \| CoupledDisp | 8 |
| reader = DecoupledOther; writer = CoupledFMA \| IMADLo | 8 |
| reader = DecoupledOther; writer = IMADWideLower | 8 |
| reader = DecoupledOther; writer = IMADWideUpper | 8 |
| reader = DecoupledOther; writer = RedirectedFP64 | 9 |
| reader = DecoupledOther; writer = RedirectedFP16 | 8 |
| reader = DecoupledOther; writer = RedirectedHMMA_884_F16(_) | 13 |
| reader = DecoupledOther; writer = RedirectedHMMA_884_F32(_) | 10 |
| reader = DecoupledOther; writer = RedirectedHMMA_1688 | 14 |
| reader = DecoupledOther; writer = RedirectedHMMA_16816 | 22 |
| reader = DecoupledOther; writer = IMMA(_) | 10 |
| reader = DecoupledOther; writer = _ | 1 |
| reader = BMov \| GuardPredicate | not allowed |

### RegLatencySM75::write_after_write

| Case | Value |
|---|---|
| writer1 = IMADWideAB \| DecoupledOther | not allowed |
| writer2 = CoupledDisp64; writer1 = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper | 1 |
| writer2 = CoupledDisp64; writer1 = RedirectedFP64 | 4 |
| writer2 = CoupledDisp64; writer1 = RedirectedFP16 | 3 |
| writer2 = CoupledDisp64; writer1 = RedirectedHMMA_884_F16(_) | 8 |
| writer2 = CoupledDisp64; writer1 = RedirectedHMMA_884_F32(_) | pred(has_pred, 2, 2) |
| writer2 = CoupledDisp64; writer1 = RedirectedHMMA_1688 | 9 |
| writer2 = CoupledDisp64; writer1 = RedirectedHMMA_16816 | 17 |
| writer2 = CoupledDisp64; writer1 = IMMA(_) | 5 |
| writer2 = CoupledDisp64; writer1 = _ | 1 |
| writer2 = CoupledDisp \| CoupledAlu; writer1 = CoupledDisp64 | 2 |
| writer2 = CoupledDisp \| CoupledAlu; writer1 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper | 1 |
| writer2 = CoupledDisp \| CoupledAlu; writer1 = RedirectedFP64 | pred(has_pred, 4, 1) |
| writer2 = CoupledDisp \| CoupledAlu; writer1 = RedirectedFP16 | pred(has_pred, 3, 1) |
| writer2 = CoupledDisp \| CoupledAlu; writer1 = RedirectedHMMA_884_F16(_) | pred(has_pred, 8, 1) |
| writer2 = CoupledDisp \| CoupledAlu; writer1 = RedirectedHMMA_884_F32(_) | pred(has_pred, 5, 1) |
| writer2 = CoupledDisp \| CoupledAlu; writer1 = RedirectedHMMA_1688 | pred(has_pred, 9, 1) |
| writer2 = CoupledDisp \| CoupledAlu; writer1 = RedirectedHMMA_16816 | pred(has_pred, 17, 1) |
| writer2 = CoupledDisp \| CoupledAlu; writer1 = IMMA(_) | pred(has_pred, 5, 1) |
| writer2 = CoupledDisp \| CoupledAlu; writer1 = _ | 1 |
| writer2 = CoupledFMA \| IMADLo; writer1 = CoupledDisp64 | 2 |
| writer2 = CoupledFMA \| IMADLo; writer1 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower | 1 |
| writer2 = CoupledFMA \| IMADLo; writer1 = IMADWideUpper | pred(has_pred, 1, 1) |
| writer2 = CoupledFMA \| IMADLo; writer1 = RedirectedFP64 | pred(has_pred, 4, 1) |
| writer2 = CoupledFMA \| IMADLo; writer1 = RedirectedFP16 | pred(has_pred, 3, 1) |
| writer2 = CoupledFMA \| IMADLo; writer1 = RedirectedHMMA_884_F16(_) | pred(has_pred, 8, 1) |
| writer2 = CoupledFMA \| IMADLo; writer1 = RedirectedHMMA_884_F32(_) | pred(has_pred, 5, 1) |
| writer2 = CoupledFMA \| IMADLo; writer1 = RedirectedHMMA_1688 | pred(has_pred, 9, 1) |
| writer2 = CoupledFMA \| IMADLo; writer1 = RedirectedHMMA_16816 | pred(has_pred, 17, 1) |
| writer2 = CoupledFMA \| IMADLo; writer1 = IMMA(_) | pred(has_pred, 5, 1) |
| writer2 = CoupledFMA \| IMADLo; writer1 = _ | 1 |
| writer2 = IMADWideLower; writer1 = CoupledDisp64 | pred(has_pred, 2, 2) |
| writer2 = IMADWideLower; writer1 = CoupledDisp \| CoupledAlu | pred(has_pred, 2, 1) |
| writer2 = IMADWideLower; writer1 = CoupledFMA \| IMADLo | pred(has_pred, 1, 1) |
| writer2 = IMADWideLower; writer1 = IMADWideLower | 1 |
| writer2 = IMADWideLower; writer1 = IMADWideUpper | 1 |
| writer2 = IMADWideLower; writer1 = RedirectedFP64 | pred(has_pred, 4, 3) |
| writer2 = IMADWideLower; writer1 = RedirectedFP16 | pred(has_pred, 3, 3) |
| writer2 = IMADWideLower; writer1 = RedirectedHMMA_884_F16(_) | pred(has_pred, 8, 3) |
| writer2 = IMADWideLower; writer1 = RedirectedHMMA_884_F32(_) | pred(has_pred, 5, 3) |
| writer2 = IMADWideLower; writer1 = RedirectedHMMA_1688 | pred(has_pred, 9, 3) |
| writer2 = IMADWideLower; writer1 = RedirectedHMMA_16816 | pred(has_pred, 17, 3) |
| writer2 = IMADWideLower; writer1 = IMMA(_) | pred(has_pred, 5, 3) |
| writer2 = IMADWideLower; writer1 = _ | 1 |
| writer2 = IMADWideUpper; writer1 = CoupledDisp64 | pred(has_pred, 1, 1) |
| writer2 = IMADWideUpper; writer1 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper | 1 |
| writer2 = IMADWideUpper; writer1 = RedirectedFP64 | pred(has_pred, 4, 1) |
| writer2 = IMADWideUpper; writer1 = RedirectedFP16 | pred(has_pred, 3, 1) |
| writer2 = IMADWideUpper; writer1 = RedirectedHMMA_884_F16(_) | pred(has_pred, 8, 1) |
| writer2 = IMADWideUpper; writer1 = RedirectedHMMA_884_F32(_) | pred(has_pred, 5, 1) |
| writer2 = IMADWideUpper; writer1 = RedirectedHMMA_1688 | pred(has_pred, 9, 1) |
| writer2 = IMADWideUpper; writer1 = RedirectedHMMA_16816 | pred(has_pred, 17, 1) |
| writer2 = IMADWideUpper; writer1 = IMMA(_) | pred(has_pred, 5, 1) |
| writer2 = IMADWideUpper; writer1 = _ | 1 |
| writer2 = RedirectedFP64; writer1 = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper | 2 |
| writer2 = RedirectedFP64; writer1 = RedirectedFP64 | 1 |
| writer2 = RedirectedFP64; writer1 = RedirectedFP16 | 2 |
| writer2 = RedirectedFP64; writer1 = RedirectedHMMA_884_F16(_) | 5 |
| writer2 = RedirectedFP64; writer1 = RedirectedHMMA_884_F32(_) | 2 |
| writer2 = RedirectedFP64; writer1 = RedirectedHMMA_1688 | 6 |
| writer2 = RedirectedFP64; writer1 = RedirectedHMMA_16816 | 14 |
| writer2 = RedirectedFP64; writer1 = IMMA(_) | 2 |
| writer2 = RedirectedFP64; writer1 = _ | 1 |
| writer2 = RedirectedFP16; writer1 = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper | 2 |
| writer2 = RedirectedFP16; writer1 = RedirectedFP64 | pred(has_pred, 1, 1) |
| writer2 = RedirectedFP16; writer1 = RedirectedFP16 | 1 |
| writer2 = RedirectedFP16; writer1 = RedirectedHMMA_884_F16(_) | pred(has_pred, 6, 1) |
| writer2 = RedirectedFP16; writer1 = RedirectedHMMA_884_F32(_) | pred(has_pred, 3, 1) |
| writer2 = RedirectedFP16; writer1 = RedirectedHMMA_1688 | pred(has_pred, 7, 1) |
| writer2 = RedirectedFP16; writer1 = RedirectedHMMA_16816 | pred(has_pred, 15, 1) |
| writer2 = RedirectedFP16; writer1 = IMMA(_) | pred(has_pred, 3, 1) |
| writer2 = RedirectedFP16; writer1 = _ | 1 |
| writer2 = RedirectedHMMA_884_F16(_); writer1 = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper | 2 |
| writer2 = RedirectedHMMA_884_F16(_); writer1 = RedirectedFP64 | pred(has_pred, 3, 2) |
| writer2 = RedirectedHMMA_884_F16(_); writer1 = RedirectedFP16 | pred(has_pred, 2, 2) |
| writer2 = RedirectedHMMA_884_F16(_); writer1 = RedirectedHMMA_884_F16(_) | 1 |
| writer2 = RedirectedHMMA_884_F16(_); writer1 = RedirectedHMMA_884_F32(_) | pred(has_pred, 2, 4) |
| writer2 = RedirectedHMMA_884_F16(_); writer1 = RedirectedHMMA_1688 | pred(has_pred, 6, 4) |
| writer2 = RedirectedHMMA_884_F16(_); writer1 = RedirectedHMMA_16816 | pred(has_pred, 16, 2) |
| writer2 = RedirectedHMMA_884_F16(_); writer1 = IMMA(_) | pred(has_pred, 2, 4) |
| writer2 = RedirectedHMMA_884_F16(_); writer1 = _ | 1 |
| writer2 = RedirectedHMMA_884_F32(_); writer1 = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper | 2 |
| writer2 = RedirectedHMMA_884_F32(_); writer1 = RedirectedFP64 | pred(has_pred, 3, 2) |
| writer2 = RedirectedHMMA_884_F32(_); writer1 = RedirectedFP16 | pred(has_pred, 2, 2) |
| writer2 = RedirectedHMMA_884_F32(_); writer1 = RedirectedHMMA_884_F16(_) | pred(has_pred, 4, 5) |
| writer2 = RedirectedHMMA_884_F32(_); writer1 = RedirectedHMMA_884_F32(_) | 1 |
| writer2 = RedirectedHMMA_884_F32(_); writer1 = RedirectedHMMA_1688 | pred(has_pred, 6, 4) |
| writer2 = RedirectedHMMA_884_F32(_); writer1 = RedirectedHMMA_16816 | pred(has_pred, 16, 2) |
| writer2 = RedirectedHMMA_884_F32(_); writer1 = IMMA(_) | pred(has_pred, 2, 4) |
| writer2 = RedirectedHMMA_884_F32(_); writer1 = _ | 1 |
| writer2 = RedirectedHMMA_1688; writer1 = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper \| RedirectedFP64 \| RedirectedFP16 | 2 |
| writer2 = RedirectedHMMA_1688; writer1 = RedirectedHMMA_884_F16(_) | 4 |
| writer2 = RedirectedHMMA_1688; writer1 = RedirectedHMMA_884_F32(_) | 2 |
| writer2 = RedirectedHMMA_1688; writer1 = RedirectedHMMA_1688 | 1 |
| writer2 = RedirectedHMMA_1688; writer1 = RedirectedHMMA_16816 | 16 |
| writer2 = RedirectedHMMA_1688; writer1 = IMMA(_) | 2 |
| writer2 = RedirectedHMMA_1688; writer1 = _ | 1 |
| writer2 = RedirectedHMMA_16816; writer1 = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper \| RedirectedFP64 \| RedirectedFP16 | 2 |
| writer2 = RedirectedHMMA_16816; writer1 = RedirectedHMMA_884_F16(_) | 4 |
| writer2 = RedirectedHMMA_16816; writer1 = RedirectedHMMA_884_F32(_) | 2 |
| writer2 = RedirectedHMMA_16816; writer1 = RedirectedHMMA_1688 | 6 |
| writer2 = RedirectedHMMA_16816; writer1 = RedirectedHMMA_16816 | 1 |
| writer2 = RedirectedHMMA_16816; writer1 = IMMA(_) | 2 |
| writer2 = RedirectedHMMA_16816; writer1 = _ | 1 |
| writer2 = IMMA(_); writer1 = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper | pred(has_pred, 2, 2) |
| writer2 = IMMA(_); writer1 = RedirectedFP64 | pred(has_pred, 2, 3) |
| writer2 = IMMA(_); writer1 = RedirectedFP16 | pred(has_pred, 2, 2) |
| writer2 = IMMA(_); writer1 = RedirectedHMMA_884_F16(_) | pred(has_pred, 2, 7) |
| writer2 = IMMA(_); writer1 = RedirectedHMMA_884_F32(_) | pred(has_pred, 2, 4) |
| writer2 = IMMA(_); writer1 = RedirectedHMMA_1688 | pred(has_pred, 6, 4) |
| writer2 = IMMA(_); writer1 = RedirectedHMMA_16816 | pred(has_pred, 14, 4) |
| writer2 = IMMA(_); writer1 = IMMA(_) | 1 |
| writer2 = IMMA(_); writer1 = _ | 1 |
| writer2 = Decoupled; writer1 = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper \| RedirectedFP64 \| RedirectedFP16 \| RedirectedHMMA_884_F16(_) \| RedirectedHMMA_884_F32(_) \| RedirectedHMMA_1688 | 6 |
| writer2 = Decoupled; writer1 = RedirectedHMMA_16816 | 14 |
| writer2 = Decoupled; writer1 = IMMA(_) | 2 |
| writer2 = Decoupled; writer1 = _ | 1 |
| writer2 = BMov; writer1 = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper \| RedirectedFP64 \| RedirectedFP16 \| RedirectedHMMA_884_F16(_) \| RedirectedHMMA_884_F32(_) \| RedirectedHMMA_1688 | 9 |
| writer2 = BMov; writer1 = RedirectedHMMA_16816 | 14 |
| writer2 = BMov; writer1 = IMMA(_) | 9 |
| writer2 = BMov; writer1 = _ | 1 |
| writer2 = IMADWideAB \| DecoupledOther \| GuardPredicate | not allowed |

### RegLatencySM75::write_after_read

| Case | Value |
|---|---|
| writer = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper; reader = RedirectedHMMA_1688 | 5 |
| writer = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper; reader = RedirectedHMMA_16816 | 13 |
| writer = CoupledDisp64 \| CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideLower \| IMADWideUpper; reader = _ | 1 |
| writer = RedirectedFP64; reader = RedirectedFP64 | 1 |
| writer = RedirectedFP64; reader = RedirectedHMMA_1688 | 6 |
| writer = RedirectedFP64; reader = RedirectedHMMA_16816 | 14 |
| writer = RedirectedFP64; reader = Decoupled | 1 |
| writer = RedirectedFP64; reader = _ | 2 |
| writer = RedirectedFP16; reader = RedirectedFP16 | 1 |
| writer = RedirectedFP16; reader = RedirectedHMMA_1688 | 6 |
| writer = RedirectedFP16; reader = RedirectedHMMA_16816 | 14 |
| writer = RedirectedFP16; reader = Decoupled | 1 |
| writer = RedirectedFP16; reader = _ | 2 |
| writer = RedirectedHMMA_884_F16(_); reader = RedirectedHMMA_884_F16(_) | 1 |
| writer = RedirectedHMMA_884_F16(_); reader = RedirectedHMMA_1688 | 6 |
| writer = RedirectedHMMA_884_F16(_); reader = RedirectedHMMA_16816 | 14 |
| writer = RedirectedHMMA_884_F16(_); reader = Decoupled | 1 |
| writer = RedirectedHMMA_884_F16(_); reader = _ | 2 |
| writer = RedirectedHMMA_884_F32(_); reader = RedirectedHMMA_884_F32(_) | 1 |
| writer = RedirectedHMMA_884_F32(_); reader = RedirectedHMMA_1688 | 6 |
| writer = RedirectedHMMA_884_F32(_); reader = RedirectedHMMA_16816 | 14 |
| writer = RedirectedHMMA_884_F32(_); reader = Decoupled | 1 |
| writer = RedirectedHMMA_884_F32(_); reader = _ | 2 |
| writer = RedirectedHMMA_1688; reader = RedirectedHMMA_1688 | 1 |
| writer = RedirectedHMMA_1688; reader = RedirectedHMMA_16816 | 14 |
| writer = RedirectedHMMA_1688; reader = Decoupled | 1 |
| writer = RedirectedHMMA_1688; reader = _ | 2 |
| writer = RedirectedHMMA_16816; reader = RedirectedHMMA_1688 | 6 |
| writer = RedirectedHMMA_16816; reader = RedirectedHMMA_16816 | 1 |
| writer = RedirectedHMMA_16816; reader = Decoupled | 1 |
| writer = RedirectedHMMA_16816; reader = _ | 2 |
| writer = IMMA(_); reader = RedirectedHMMA_1688 | 6 |
| writer = IMMA(_); reader = RedirectedHMMA_16816 | 14 |
| writer = IMMA(_); reader = IMMA(_) | 1 |
| writer = IMMA(_); reader = Decoupled | 1 |
| writer = IMMA(_); reader = _ | 2 |
| writer = Decoupled; reader = RedirectedHMMA_1688 | 2 |
| writer = Decoupled; reader = RedirectedHMMA_16816 | 14 |
| writer = Decoupled; reader = Decoupled | 1 |
| writer = Decoupled; reader = _ | 2 |
| writer = BMov; reader = RedirectedHMMA_1688 | 9 |
| writer = BMov; reader = RedirectedHMMA_16816 | 14 |
| writer = BMov; reader = Decoupled | 1 |
| writer = BMov; reader = _ | 9 |
| writer = IMADWideAB \| DecoupledOther \| GuardPredicate | not allowed |

### RegLatencySM75::pred_read_after_write

| Case | Value |
|---|---|
| reader = CoupledDisp; writer = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower | 12 |
| reader = CoupledDisp; writer = RedirectedFP64 | 15 |
| reader = CoupledDisp; writer = RedirectedFP16 | 14 |
| reader = CoupledDisp; writer = Decoupled | 1 |
| reader = CoupledDisp; writer = _ | not allowed |
| reader = CoupledAlu; writer = CoupledDisp \| CoupledAlu | 4 |
| reader = CoupledAlu; writer = CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower | 5 |
| reader = CoupledAlu; writer = RedirectedFP64 | 9 |
| reader = CoupledAlu; writer = RedirectedFP16 | 8 |
| reader = CoupledAlu; writer = Decoupled | 1 |
| reader = CoupledAlu; writer = _ | not allowed |
| reader = CoupledFMA \| IMADLo; writer = CoupledDisp \| CoupledAlu | 5 |
| reader = CoupledFMA \| IMADLo; writer = CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower | 4 |
| reader = CoupledFMA \| IMADLo; writer = RedirectedFP64 | 9 |
| reader = CoupledFMA \| IMADLo; writer = RedirectedFP16 | 8 |
| reader = CoupledFMA \| IMADLo; writer = Decoupled | 1 |
| reader = CoupledFMA \| IMADLo; writer = _ | not allowed |
| reader = IMADWideUpper \| IMADWideLower; writer = CoupledDisp \| CoupledAlu | 5 |
| reader = IMADWideUpper \| IMADWideLower; writer = CoupledFMA \| IMADLo | 4 |
| reader = IMADWideUpper \| IMADWideLower; writer = IMADWideUpper \| IMADWideLower | 2 |
| reader = IMADWideUpper \| IMADWideLower; writer = RedirectedFP64 | 9 |
| reader = IMADWideUpper \| IMADWideLower; writer = RedirectedFP16 | 8 |
| reader = IMADWideUpper \| IMADWideLower; writer = Decoupled | 1 |
| reader = IMADWideUpper \| IMADWideLower; writer = _ | not allowed |
| reader = RedirectedFP64; writer = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower | 12 |
| reader = RedirectedFP64; writer = RedirectedFP64 | 8 |
| reader = RedirectedFP64; writer = RedirectedFP16 | 14 |
| reader = RedirectedFP64; writer = Decoupled | 1 |
| reader = RedirectedFP64; writer = _ | not allowed |
| reader = RedirectedFP16; writer = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower | 12 |
| reader = RedirectedFP16; writer = RedirectedFP64 | 15 |
| reader = RedirectedFP16; writer = RedirectedFP16 | 6 |
| reader = RedirectedFP16; writer = Decoupled | 1 |
| reader = RedirectedFP16; writer = _ | not allowed |
| reader = Decoupled \| GuardPredicate; writer = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower | 12 |
| reader = Decoupled \| GuardPredicate; writer = RedirectedFP64 | 15 |
| reader = Decoupled \| GuardPredicate; writer = RedirectedFP16 | 14 |
| reader = Decoupled \| GuardPredicate; writer = Decoupled | 1 |
| reader = Decoupled \| GuardPredicate; writer = _ | not allowed |
| reader = _ | not allowed |

### RegLatencySM75::pred_write_after_write

| Case | Value |
|---|---|
| writer2 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo; writer1 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower | 1 |
| writer2 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo; writer1 = RedirectedFP64 | pred(has_pred, 4, 1) |
| writer2 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo; writer1 = RedirectedFP16 | pred(has_pred, 3, 1) |
| writer2 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo; writer1 = Decoupled | 1 |
| writer2 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo; writer1 = _ | not allowed |
| writer2 = IMADWideUpper \| IMADWideLower; writer1 = CoupledDisp \| CoupledAlu | pred(has_pred, 1, 2) |
| writer2 = IMADWideUpper \| IMADWideLower; writer1 = CoupledFMA \| IMADLo | pred(has_pred, 1, 1) |
| writer2 = IMADWideUpper \| IMADWideLower; writer1 = IMADWideUpper \| IMADWideLower | 1 |
| writer2 = IMADWideUpper \| IMADWideLower; writer1 = RedirectedFP64 | pred(has_pred, 4, 3) |
| writer2 = IMADWideUpper \| IMADWideLower; writer1 = RedirectedFP16 | pred(has_pred, 3, 3) |
| writer2 = IMADWideUpper \| IMADWideLower; writer1 = Decoupled | 1 |
| writer2 = IMADWideUpper \| IMADWideLower; writer1 = _ | not allowed |
| writer2 = RedirectedFP64; writer1 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower | pred(has_pred, 2, 2) |
| writer2 = RedirectedFP64; writer1 = RedirectedFP64 | 1 |
| writer2 = RedirectedFP64; writer1 = RedirectedFP16 | pred(has_pred, 2, 4) |
| writer2 = RedirectedFP64; writer1 = Decoupled | 1 |
| writer2 = RedirectedFP64; writer1 = _ | not allowed |
| writer2 = RedirectedFP16; writer1 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower | pred(has_pred, 2, 4) |
| writer2 = RedirectedFP16; writer1 = RedirectedFP64 | pred(has_pred, 2, 7) |
| writer2 = RedirectedFP16; writer1 = RedirectedFP16 | 1 |
| writer2 = RedirectedFP16; writer1 = Decoupled | 1 |
| writer2 = RedirectedFP16; writer1 = _ | not allowed |
| writer2 = Decoupled; writer1 = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower \| RedirectedFP64 \| RedirectedFP16 | 2 |
| writer2 = Decoupled; writer1 = Decoupled | 1 |
| writer2 = Decoupled; writer1 = _ | not allowed |
| writer2 = _ | not allowed |

### RegLatencySM75::pred_write_after_read

| Case | Value |
|---|---|
| writer = CoupledDisp \| CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower | 1 |
| writer = RedirectedFP64; reader = CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower \| RedirectedFP16 | 2 |
| writer = RedirectedFP64; reader = _ | 1 |
| writer = RedirectedFP16; reader = CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower \| RedirectedFP64 | 2 |
| writer = RedirectedFP16; reader = _ | 1 |
| writer = Decoupled; reader = CoupledAlu \| CoupledFMA \| IMADLo \| IMADWideUpper \| IMADWideLower \| RedirectedFP16 \| RedirectedFP64 | 2 |
| writer = Decoupled; reader = _ | 1 |
| writer = _ | not allowed |

### URegLatencySM75::op_category

| Case | Value |
|---|---|
| op = BMsk(_) | vcoupled |
| op = BRev(_) | vcoupled |
| op = Flo(_) | vdecoupled |
| op = IAdd3(_) \| IAdd3X(_) | vcoupled |
| op = IAbs(_) | vcoupled |
| op = IDp4(_) | vcoupled |
| op = IMnMx(_) | vcoupled |
| op = IMad(_) | vcoupled |
| op = IMad64(_) | vcoupled |
| op = ISetP(_) | vcoupled |
| op = ALd(_) \| ASt(_) \| Ld(_) \| Ldsm(_) \| St(_) \| Atom(_) | vdecoupled |
| op = SuLd(_) \| SuSt(_) \| SuAtom(_) | vdecoupled |
| op = Ldc(_) | if uniform_op { Uldc } else { vdecoupled } |
| op = Ldcg(_) | Uldc |
| op = Lea(_) | vcoupled |
| op = LeaX(_) | vcoupled |
| op = Lop2(_) \| Lop3(_) | vcoupled |
| op = MuFu(_) | vdecoupled |
| op = Mov(_) | if uniform_op { Umov } else { vcoupled } |
| op = PLop3(_) | vcoupled |
| op = PopC(_) | vdecoupled |
| op = Prmt(_) | vcoupled |
| op = PSetP(_) | vcoupled |
| op = Sel(_) | vcoupled |
| op = Sgxt(_) | vcoupled |
| op = Shf(_) | vcoupled |
| op = Shfl(_) | vdecoupled |
| op = I2F(_) | vdecoupled |
| op = F2I(_) | vdecoupled |
| op = F2F(_) | vdecoupled |
| op = R2UR(_), as writer | R2UR (not allowed as uniform reader) |
| op = S2R(_) (S2UR), as writer | R2UR (not allowed as uniform reader) |
| op = Vote(_) | VoteU |
| op = FRnd(_) | vdecoupled |
| op = FAdd(_) \| FMul(_) \| FFma(_) \| FSet(_) \| FSetP(_) \| FMnMx(_) \| HAdd2(_) \| HMul2(_) \| HSet2(_) \| HFma2(_) \| HSetP2(_) | vcoupled |
| op = DMul(_) \| DFma(_) \| DAdd(_) \| DSetP(_) | vdecoupled |
| op = _ | not allowed |

### URegLatencySM75::read_after_write

| Case | Value |
|---|---|
| reader = Udp; writer = Udp | 4 |
| reader = Udp; writer = R2UR | 2 |
| reader = Udp; writer = Uldc \| VoteU \| Umov | 2 |
| reader = Udp; writer = _ | not allowed |
| reader = VectorCoupled; writer = Udp | 6 |
| reader = VectorCoupled; writer = R2UR | 2 |
| reader = VectorCoupled; writer = Uldc \| VoteU \| Umov | 2 |
| reader = VectorCoupled; writer = _ | not allowed |
| reader = VectorDecoupled; writer = Udp | 9 |
| reader = VectorDecoupled; writer = R2UR | 2 |
| reader = VectorDecoupled; writer = Uldc \| VoteU \| Umov | 2 |
| reader = VectorDecoupled; writer = _ | not allowed |
| reader = Uldc \| VectorCoupledBindless \| VectorDecoupledBindless; writer = Udp | 12 |
| reader = Uldc \| VectorCoupledBindless \| VectorDecoupledBindless; writer = R2UR | 2 |
| reader = Uldc \| VectorCoupledBindless \| VectorDecoupledBindless; writer = Uldc \| VoteU \| Umov | 5 |
| reader = Uldc \| VectorCoupledBindless \| VectorDecoupledBindless; writer = _ | not allowed |
| reader = Umov; writer = Udp | 7 |
| reader = Umov; writer = R2UR | 2 |
| reader = Umov; writer = Uldc \| VoteU \| Umov | 2 |
| reader = Umov; writer = _ | not allowed |
| reader = _ | not allowed |

### URegLatencySM75::write_after_write

| Case | Value |
|---|---|
| writer2 = Udp; writer1 = Udp | 1 |
| writer2 = Udp; writer1 = R2UR | 2 |
| writer2 = Udp; writer1 = Uldc \| VoteU \| Umov | 1 |
| writer2 = Udp; writer1 = _ | not allowed |
| writer2 = R2UR; writer1 = Udp | pred(has_pred, 4, 6) |
| writer2 = R2UR; writer1 = R2UR | 2 |
| writer2 = R2UR; writer1 = Uldc \| VoteU \| Umov | 4 |
| writer2 = R2UR; writer1 = _ | not allowed |
| writer2 = Uldc \| VoteU \| Umov; writer1 = Udp | 7 |
| writer2 = Uldc \| VoteU \| Umov; writer1 = R2UR | 2 |
| writer2 = Uldc \| VoteU \| Umov; writer1 = Uldc \| VoteU \| Umov | 1 |
| writer2 = Uldc \| VoteU \| Umov; writer1 = _ | not allowed |
| writer2 = _ | not allowed |

### URegLatencySM75::write_after_read

| Case | Value |
|---|---|
| writer = Udp | 1 |
| writer = R2UR | 1 |
| writer = Uldc \| VoteU \| Umov; reader = Udp | 3 |
| writer = Uldc \| VoteU \| Umov; reader = _ | 1 |
| writer = _ | not allowed |

### URegLatencySM75::pred_read_after_write

| Case | Value |
|---|---|
| reader = Udp \| Uldc; writer = Udp | 4 |
| reader = Udp \| Uldc; writer = VoteU | 1 |
| reader = Udp \| Uldc; writer = _ | not allowed |
| reader = VectorCoupled; writer = Udp | 6 |
| reader = VectorCoupled; writer = VoteU | 1 |
| reader = VectorCoupled; writer = _ | not allowed |
| reader = GuardPredicate; writer = Udp | 11 |
| reader = GuardPredicate; writer = VoteU | 5 |
| reader = GuardPredicate; writer = _ | not allowed |
| reader = _ | not allowed |

### URegLatencySM75::pred_write_after_write

| Case | Value |
|---|---|
| writer2 = Udp | 1 |
| writer2 = VoteU; writer1 = Udp | 7 |
| writer2 = VoteU; writer1 = VoteU | 1 |
| writer2 = VoteU; writer1 = _ | not allowed |
| writer2 = _ | not allowed |

### URegLatencySM75::pred_write_after_read

| Case | Value |
|---|---|
| writer = Udp | 1 |
| writer = VoteU; reader = Udp | 2 |
| writer = VoteU; reader = _ | 1 |
| writer = _ | not allowed |

### SM75Latency::needs_scoreboards

| Case | Value |
|---|---|
| instruction is uniform; URegLatencySM75::op_category(op, as writer) = R2UR | true |
| instruction is uniform; any other category | false |
| not uniform; RegLatencySM75::op_category(op, as writer) = RedirectedFP64 \| RedirectedHMMA_884_F16(_) \| RedirectedHMMA_884_F32(_) \| RedirectedHMMA_1688 \| RedirectedHMMA_16816 \| IMMA(_) \| Decoupled | true |
| not uniform; any other category | false |

### SM75Latency::raw

| Case | Value |
|---|---|
| dst_file = GPR; read = Some(op) | op_category(op, true, src_idx) |
| dst_file = GPR; read = None | RedirectedFP64 |
| dst_file = UGPR; read = Some(op) | op_category(op, true, src_idx) |
| dst_file = UGPR; read = None | Uldc |
| dst_file = Pred; read = Some(op) | op_category(op, true, src_idx) |
| dst_file = Pred; read = None | GuardPredicate |
| dst_file = UPred; read = Some(op) | op_category(op, true, src_idx) |
| dst_file = UPred; read = None | GuardPredicate |
| dst_file = Bar | 0 |
| dst_file = _ | not allowed |

### SM75Latency::war

| Case | Value |
|---|---|
| dst_file = GPR | let write_latency = op_category(write, false, dst_idx); let read_latency = op_category(read, true, src_idx); write_after_read(read_latency, write_latency) |
| dst_file = UGPR | let write_latency = op_category(write, false, dst_idx); let read_latency = op_category(read, true, src_idx); write_after_read(read_latency, write_latency) |
| dst_file = Pred | let write_latency = op_category(write, false, dst_idx); let read_latency = op_category(read, true, src_idx); pred_write_after_read( read_latency, write_latency, ) |
| dst_file = UPred | let write_latency = op_category(write, false, dst_idx); let read_latency = op_category(read, true, src_idx); pred_write_after_read( read_latency, write_latency, ) |
| dst_file = _ | not allowed |

### SM75Latency::waw

| Case | Value |
|---|---|
| dst_file = GPR | let write1_latency = op_category(a, false, a_dst_idx); let write2_latency = op_category(b, false, b_dst_idx); write_after_write( write1_latency, write2_latency, a_op_pred, ) |
| dst_file = UGPR | let write1_latency = op_category(a, false, a_dst_idx); let write2_latency = op_category(b, false, b_dst_idx); write_after_write( write1_latency, write2_latency, a_op_pred, ) |
| dst_file = Pred | let write1_latency = op_category(a, false, a_dst_idx); let write2_latency = op_category(b, false, b_dst_idx); pred_write_after_write( write1_latency, write2_latency, a_op_pred, ) |
| dst_file = UPred | let write1_latency = op_category(a, false, a_dst_idx); let write2_latency = op_category(b, false, b_dst_idx); pred_write_after_write( write1_latency, write2_latency, ) |
| dst_file = _ | not allowed |

## Ampere and Ada (SM 8.0 to 8.9)

### RegLatencySM80::op_category

| Case | Value |
|---|---|
| op = IMad(_) \| IMul(_) | CoupledFMA |
| op = IMad64(_), as reader of source 0 or 1 | IMADWideReadAB |
| op = IMad64(_), as reader of source 2 | IMADWideReadCL |
| op = IMad64(_), as reader of any other source | not allowed |
| op = IMad64(_), as writer | IMADWideWriteDH |
| op = PopC(_) | Decoupled |
| op = IAdd3(_) \| IAdd3X(_) | CoupledAlu |
| op = BMsk(_) | CoupledAlu |
| op = Sgxt(_) | CoupledAlu |
| op = Lop3(_) | CoupledAlu |
| op = Flo(_) | Decoupled |
| op = ISetP(_) | CoupledAlu |
| op = IAbs(_) | CoupledAlu |
| op = Lea(_) | CoupledAlu |
| op = LeaX(_) | CoupledAlu |
| op = IMnMx(_) | CoupledAlu |
| op = I2I(_) | CoupledAlu |
| op = Shf(_) | CoupledAlu |
| op = F2FP(_) | CoupledAlu |
| op = FFma(_) | CoupledFMA |
| op = FAdd(_) | CoupledFMA |
| op = FMul(_) | CoupledFMA |
| op = FMnMx(_) | CoupledAlu |
| op = FSwzAdd(_) | CoupledFMA |
| op = FSet(_) | CoupledAlu |
| op = FSetP(_) | CoupledAlu |
| op = DAdd(_) \| DFma(_) \| DMul(_) \| DSetP(_) | RedirectedFP64 |
| op = DMnMx(_) | RedirectedFP64 |
| op = HAdd2(hadd2) | if hadd2.f32 { FP16_F32 } else { FP16 } |
| op = HFma2(_) \| HMul2(_) | FP16 |
| op = HSet2(_) \| HSetP2(_) \| HMnMx2(_) | FP16_Alu |
| op = Hmma(h); (h.mat_size, h.dst_type, h.src_type) = (M16N8K8, F32, F16) | MMA_1x_collect |
| op = Hmma(h); (h.mat_size, h.dst_type, h.src_type) = (M16N8K8, F16, _) | MMA_1x_collect |
| op = Hmma(h); (h.mat_size, h.dst_type, h.src_type) = (M16N8K16, _, _) | MMA_2x_collect |
| op = Hmma(h); (h.mat_size, h.dst_type, h.src_type) = _ | not allowed |
| op = Ipa(_) | DecoupledAgu |
| op = MuFu(_) | Decoupled |
| op = F2F(_) | Decoupled |
| op = F2I(_) | Decoupled |
| op = I2F(_) | Decoupled |
| op = FRnd(_) | Decoupled |
| op = AL2P(_) | Decoupled |
| op = Mov(_) | CoupledAlu |
| op = Movm(_) | DecoupledAgu |
| op = Sel(_) | CoupledAlu |
| op = BRev(_) | Decoupled |
| op = PLop3(_) | CoupledAlu |
| op = Prmt(_) | CoupledAlu |
| op = Nop(_) | CoupledDisp64 |
| op = Vote(_) | CoupledAlu |
| op = Match(_) | Decoupled |
| op = S2R(_) | Decoupled |
| op = R2UR(_) \| Redux(_), as reader | Decoupled (not allowed as GPR writer) |
| op = CS2R(cs2r) | if cs2r.dst.comps() == 2 { CoupledDisp64 } else { CoupledAlu } |
| op = BMov(bmov); bmov.dst = Reg(_) | Cbu |
| op = BMov(bmov); bmov.dst = _ | Cbu |
| op = Bar(_) | DecoupledAgu |
| op = Imma(i); (i.mat_size, i.src_types[0]) = (M16N8K64, _) | MMA_2x_collect |
| op = Imma(i); (i.mat_size, i.src_types[0]) = (M16N8K32, I8 \| U8) | MMA_2x_collect |
| op = Imma(i); (i.mat_size, i.src_types[0]) = (M16N8K16, _) | MMA_1x_collect |
| op = Imma(i); (i.mat_size, i.src_types[0]) = (M8N8K32, _) | IMMA_88 |
| op = Imma(i); (i.mat_size, i.src_types[0]) = (M8N8K16, _) | IMMA_88 |
| op = Imma(i); (i.mat_size, i.src_types[0]) = _ | not allowed |
| op = IDp4(_) | CoupledFMA |
| op = BClear(_) | Decoupled |
| op = Bra(_) | Decoupled |
| op = BSSy(_) | Decoupled |
| op = Kill(_) | Decoupled |
| op = Exit(_) | Decoupled |
| op = BSync(_) | Decoupled |
| op = Tex(_) | Decoupled |
| op = Tld(_) | Decoupled |
| op = Tld4(_) | Decoupled |
| op = Tmml(_) | Decoupled |
| op = Txd(_) | Decoupled |
| op = Txq(_) | Decoupled |
| op = Ldc(_) | Decoupled |
| op = ALd(_) | DecoupledAgu |
| op = ASt(_) | DecoupledAgu |
| op = Out(_) | DecoupledAgu |
| op = OutFinal(_) | DecoupledAgu |
| op = Ld(_) | DecoupledAgu |
| op = St(_) | DecoupledAgu |
| op = Atom(_) | DecoupledAgu |
| op = CCtl(_) | DecoupledAgu |
| op = MemBar(_) | Decoupled |
| op = SuLd(_) | Decoupled |
| op = SuSt(_) | Decoupled |
| op = SuAtom(_) | Decoupled |
| op = PixLd(_) | DecoupledAgu |
| op = Isberd(_) | DecoupledAgu |
| op = Isbewr(_) | DecoupledAgu |
| op = LdTram(_) | DecoupledAgu |
| op = Shfl(_) | DecoupledAgu |
| op = Ldsm(_) | DecoupledAgu |
| op = Nanosleep(_) | Decoupled |
| op = TtuOpen(_) \| TtuGo(_) \| TtuLd(_) \| TtuSt(_) | DecoupledAgu |
| op = TtuMacroFuse(_) | CoupledAlu |
| op = x | not allowed |

### RegLatencySM80::read_after_write

| Case | Value |
|---|---|
| reader = CoupledAlu; writer = CoupledAlu | 4 |
| reader = CoupledAlu; writer = CoupledDisp64 | 6 |
| reader = CoupledAlu; writer = CoupledFMA | 5 |
| reader = CoupledAlu; writer = IMADWideWriteDL | 3 |
| reader = CoupledAlu; writer = IMADWideWriteDH | 5 |
| reader = CoupledAlu; writer = FP16 | 5 |
| reader = CoupledAlu; writer = FP16_Alu | 5 |
| reader = CoupledAlu; writer = FP16_F32 | 5 |
| reader = CoupledAlu; writer = HFMA2_MMA | 10 |
| reader = CoupledAlu; writer = RedirectedFP64 | 10 |
| reader = CoupledAlu; writer = Clmad | 12 |
| reader = CoupledAlu; writer = IMMA_88 | 13 |
| reader = CoupledAlu; writer = MMA_1x_collect | 16 |
| reader = CoupledAlu; writer = MMA_2x_collect | 24 |
| reader = CoupledAlu; writer = DMMA | 25 |
| reader = CoupledAlu; writer = Cbu | 1 |
| reader = CoupledAlu; writer = Decoupled | 1 |
| reader = CoupledAlu; writer = DecoupledAgu | 1 |
| reader = CoupledAlu; writer = _ | not allowed |
| reader = CoupledFMA \| IMADWideReadCL; writer = CoupledAlu | 5 |
| reader = CoupledFMA \| IMADWideReadCL; writer = CoupledDisp64 | 6 |
| reader = CoupledFMA \| IMADWideReadCL; writer = CoupledFMA | 4 |
| reader = CoupledFMA \| IMADWideReadCL; writer = IMADWideWriteDL | 2 |
| reader = CoupledFMA \| IMADWideReadCL; writer = IMADWideWriteDH | 4 |
| reader = CoupledFMA \| IMADWideReadCL; writer = FP16 | 5 |
| reader = CoupledFMA \| IMADWideReadCL; writer = FP16_Alu | 5 |
| reader = CoupledFMA \| IMADWideReadCL; writer = FP16_F32 | 5 |
| reader = CoupledFMA \| IMADWideReadCL; writer = HFMA2_MMA | 10 |
| reader = CoupledFMA \| IMADWideReadCL; writer = RedirectedFP64 | 10 |
| reader = CoupledFMA \| IMADWideReadCL; writer = Clmad | 12 |
| reader = CoupledFMA \| IMADWideReadCL; writer = IMMA_88 | 13 |
| reader = CoupledFMA \| IMADWideReadCL; writer = MMA_1x_collect | 16 |
| reader = CoupledFMA \| IMADWideReadCL; writer = MMA_2x_collect | 24 |
| reader = CoupledFMA \| IMADWideReadCL; writer = DMMA | 25 |
| reader = CoupledFMA \| IMADWideReadCL; writer = Cbu | 1 |
| reader = CoupledFMA \| IMADWideReadCL; writer = Decoupled | 1 |
| reader = CoupledFMA \| IMADWideReadCL; writer = DecoupledAgu | 1 |
| reader = CoupledFMA \| IMADWideReadCL; writer = _ | not allowed |
| reader = IMADWideReadAB; writer = CoupledAlu | 5 |
| reader = IMADWideReadAB; writer = CoupledDisp64 | 6 |
| reader = IMADWideReadAB; writer = CoupledFMA | 4 |
| reader = IMADWideReadAB; writer = IMADWideWriteDL | 4 |
| reader = IMADWideReadAB; writer = IMADWideWriteDH | 6 |
| reader = IMADWideReadAB; writer = FP16 | 5 |
| reader = IMADWideReadAB; writer = FP16_Alu | 5 |
| reader = IMADWideReadAB; writer = FP16_F32 | 5 |
| reader = IMADWideReadAB; writer = HFMA2_MMA | 10 |
| reader = IMADWideReadAB; writer = RedirectedFP64 | 10 |
| reader = IMADWideReadAB; writer = Clmad | 12 |
| reader = IMADWideReadAB; writer = IMMA_88 | 13 |
| reader = IMADWideReadAB; writer = MMA_1x_collect | 16 |
| reader = IMADWideReadAB; writer = MMA_2x_collect | 24 |
| reader = IMADWideReadAB; writer = DMMA | 25 |
| reader = IMADWideReadAB; writer = Cbu | 1 |
| reader = IMADWideReadAB; writer = Decoupled | 1 |
| reader = IMADWideReadAB; writer = DecoupledAgu | 1 |
| reader = IMADWideReadAB; writer = _ | not allowed |
| reader = IMADWideReadCH; writer = CoupledAlu | 3 |
| reader = IMADWideReadCH; writer = CoupledDisp64 | 4 |
| reader = IMADWideReadCH; writer = CoupledFMA | 2 |
| reader = IMADWideReadCH; writer = IMADWideWriteDL | 2 |
| reader = IMADWideReadCH; writer = IMADWideWriteDH | 2 |
| reader = IMADWideReadCH; writer = FP16 | 3 |
| reader = IMADWideReadCH; writer = FP16_Alu | 3 |
| reader = IMADWideReadCH; writer = FP16_F32 | 3 |
| reader = IMADWideReadCH; writer = HFMA2_MMA | 8 |
| reader = IMADWideReadCH; writer = RedirectedFP64 | 8 |
| reader = IMADWideReadCH; writer = Clmad | 10 |
| reader = IMADWideReadCH; writer = IMMA_88 | 11 |
| reader = IMADWideReadCH; writer = MMA_1x_collect | 14 |
| reader = IMADWideReadCH; writer = MMA_2x_collect | 22 |
| reader = IMADWideReadCH; writer = DMMA | 23 |
| reader = IMADWideReadCH; writer = Cbu | 1 |
| reader = IMADWideReadCH; writer = Decoupled | 1 |
| reader = IMADWideReadCH; writer = DecoupledAgu | 1 |
| reader = IMADWideReadCH; writer = _ | not allowed |
| reader = FP16; writer = CoupledAlu | 5 |
| reader = FP16; writer = CoupledDisp64 | 6 |
| reader = FP16; writer = CoupledFMA | 5 |
| reader = FP16; writer = IMADWideWriteDL | 3 |
| reader = FP16; writer = IMADWideWriteDH | 5 |
| reader = FP16; writer = FP16 | 4 |
| reader = FP16; writer = FP16_Alu | 5 |
| reader = FP16; writer = FP16_F32 | 5 |
| reader = FP16; writer = HFMA2_MMA | 10 |
| reader = FP16; writer = RedirectedFP64 | 10 |
| reader = FP16; writer = Clmad | 12 |
| reader = FP16; writer = IMMA_88 | 13 |
| reader = FP16; writer = MMA_1x_collect | 16 |
| reader = FP16; writer = MMA_2x_collect | 24 |
| reader = FP16; writer = DMMA | 25 |
| reader = FP16; writer = Cbu | 1 |
| reader = FP16; writer = Decoupled | 1 |
| reader = FP16; writer = DecoupledAgu | 1 |
| reader = FP16; writer = _ | not allowed |
| reader = FP16_Alu; writer = CoupledAlu | 5 |
| reader = FP16_Alu; writer = CoupledDisp64 | 6 |
| reader = FP16_Alu; writer = CoupledFMA | 5 |
| reader = FP16_Alu; writer = IMADWideWriteDL | 3 |
| reader = FP16_Alu; writer = IMADWideWriteDH | 5 |
| reader = FP16_Alu; writer = FP16 | 5 |
| reader = FP16_Alu; writer = FP16_Alu | 4 |
| reader = FP16_Alu; writer = FP16_F32 | 5 |
| reader = FP16_Alu; writer = HFMA2_MMA | 10 |
| reader = FP16_Alu; writer = RedirectedFP64 | 10 |
| reader = FP16_Alu; writer = Clmad | 12 |
| reader = FP16_Alu; writer = IMMA_88 | 13 |
| reader = FP16_Alu; writer = MMA_1x_collect | 16 |
| reader = FP16_Alu; writer = MMA_2x_collect | 24 |
| reader = FP16_Alu; writer = DMMA | 25 |
| reader = FP16_Alu; writer = Cbu | 1 |
| reader = FP16_Alu; writer = Decoupled | 1 |
| reader = FP16_Alu; writer = DecoupledAgu | 1 |
| reader = FP16_Alu; writer = _ | not allowed |
| reader = FP16_F32; writer = CoupledAlu | 5 |
| reader = FP16_F32; writer = CoupledDisp64 | 6 |
| reader = FP16_F32; writer = CoupledFMA | 5 |
| reader = FP16_F32; writer = IMADWideWriteDL | 3 |
| reader = FP16_F32; writer = IMADWideWriteDH | 5 |
| reader = FP16_F32; writer = FP16 | 5 |
| reader = FP16_F32; writer = FP16_Alu | 5 |
| reader = FP16_F32; writer = FP16_F32 | 5 |
| reader = FP16_F32; writer = HFMA2_MMA | 10 |
| reader = FP16_F32; writer = RedirectedFP64 | 10 |
| reader = FP16_F32; writer = Clmad | 12 |
| reader = FP16_F32; writer = IMMA_88 | 13 |
| reader = FP16_F32; writer = MMA_1x_collect | 16 |
| reader = FP16_F32; writer = MMA_2x_collect | 24 |
| reader = FP16_F32; writer = DMMA | 25 |
| reader = FP16_F32; writer = Cbu | 1 |
| reader = FP16_F32; writer = Decoupled | 1 |
| reader = FP16_F32; writer = DecoupledAgu | 1 |
| reader = FP16_F32; writer = _ | not allowed |
| reader = HFMA2_MMA \| RedirectedFP64; writer = CoupledAlu | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = CoupledDisp64 | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = CoupledFMA | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = IMADWideWriteDL | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = IMADWideWriteDH | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = FP16 | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = FP16_Alu | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = FP16_F32 | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = HFMA2_MMA | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = RedirectedFP64 | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = Clmad | 12 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = IMMA_88 | 13 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = MMA_1x_collect | 16 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = MMA_2x_collect | 24 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = DMMA | 25 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = Cbu | 1 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = Decoupled | 1 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = DecoupledAgu | 1 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = _ | not allowed |
| reader = Clmad; writer = CoupledAlu | 6 |
| reader = Clmad; writer = CoupledDisp64 | 6 |
| reader = Clmad; writer = CoupledFMA | 6 |
| reader = Clmad; writer = IMADWideWriteDL | 6 |
| reader = Clmad; writer = IMADWideWriteDH | 6 |
| reader = Clmad; writer = FP16 | 6 |
| reader = Clmad; writer = FP16_Alu | 6 |
| reader = Clmad; writer = FP16_F32 | 6 |
| reader = Clmad; writer = HFMA2_MMA | 10 |
| reader = Clmad; writer = RedirectedFP64 | 10 |
| reader = Clmad; writer = Clmad | 8 |
| reader = Clmad; writer = IMMA_88 | 13 |
| reader = Clmad; writer = MMA_1x_collect | 16 |
| reader = Clmad; writer = MMA_2x_collect | 24 |
| reader = Clmad; writer = DMMA | 25 |
| reader = Clmad; writer = Cbu | 1 |
| reader = Clmad; writer = Decoupled | 1 |
| reader = Clmad; writer = DecoupledAgu | 1 |
| reader = Clmad; writer = _ | not allowed |
| reader = IMMA_88 \| MMA_1x_collect; writer = CoupledAlu | 7 |
| reader = IMMA_88 \| MMA_1x_collect; writer = CoupledDisp64 | 7 |
| reader = IMMA_88 \| MMA_1x_collect; writer = CoupledFMA | 7 |
| reader = IMMA_88 \| MMA_1x_collect; writer = IMADWideWriteDL | 7 |
| reader = IMMA_88 \| MMA_1x_collect; writer = IMADWideWriteDH | 7 |
| reader = IMMA_88 \| MMA_1x_collect; writer = FP16 | 7 |
| reader = IMMA_88 \| MMA_1x_collect; writer = FP16_Alu | 7 |
| reader = IMMA_88 \| MMA_1x_collect; writer = FP16_F32 | 7 |
| reader = IMMA_88 \| MMA_1x_collect; writer = HFMA2_MMA | 11 |
| reader = IMMA_88 \| MMA_1x_collect; writer = RedirectedFP64 | 11 |
| reader = IMMA_88 \| MMA_1x_collect; writer = Clmad | 13 |
| reader = IMMA_88 \| MMA_1x_collect; writer = IMMA_88 | 14 |
| reader = IMMA_88 \| MMA_1x_collect; writer = MMA_1x_collect | 16 |
| reader = IMMA_88 \| MMA_1x_collect; writer = MMA_2x_collect | 24 |
| reader = IMMA_88 \| MMA_1x_collect; writer = DMMA | 26 |
| reader = IMMA_88 \| MMA_1x_collect; writer = Cbu | 1 |
| reader = IMMA_88 \| MMA_1x_collect; writer = Decoupled | 1 |
| reader = IMMA_88 \| MMA_1x_collect; writer = DecoupledAgu | 1 |
| reader = IMMA_88 \| MMA_1x_collect; writer = _ | not allowed |
| reader = MMA_2x_collect; writer = CoupledAlu | 7 |
| reader = MMA_2x_collect; writer = CoupledDisp64 | 7 |
| reader = MMA_2x_collect; writer = CoupledFMA | 7 |
| reader = MMA_2x_collect; writer = IMADWideWriteDL | 7 |
| reader = MMA_2x_collect; writer = IMADWideWriteDH | 7 |
| reader = MMA_2x_collect; writer = FP16 | 7 |
| reader = MMA_2x_collect; writer = FP16_Alu | 7 |
| reader = MMA_2x_collect; writer = FP16_F32 | 7 |
| reader = MMA_2x_collect; writer = HFMA2_MMA | 11 |
| reader = MMA_2x_collect; writer = RedirectedFP64 | 11 |
| reader = MMA_2x_collect; writer = Clmad | 13 |
| reader = MMA_2x_collect; writer = IMMA_88 | 14 |
| reader = MMA_2x_collect; writer = MMA_1x_collect | 16 |
| reader = MMA_2x_collect; writer = MMA_2x_collect | 24 |
| reader = MMA_2x_collect; writer = DMMA | 26 |
| reader = MMA_2x_collect; writer = Cbu | 1 |
| reader = MMA_2x_collect; writer = Decoupled | 1 |
| reader = MMA_2x_collect; writer = DecoupledAgu | 1 |
| reader = MMA_2x_collect; writer = _ | not allowed |
| reader = DMMA; writer = CoupledAlu | 7 |
| reader = DMMA; writer = CoupledDisp64 | 7 |
| reader = DMMA; writer = CoupledFMA | 7 |
| reader = DMMA; writer = IMADWideWriteDL | 7 |
| reader = DMMA; writer = IMADWideWriteDH | 7 |
| reader = DMMA; writer = FP16 | 7 |
| reader = DMMA; writer = FP16_Alu | 7 |
| reader = DMMA; writer = FP16_F32 | 7 |
| reader = DMMA; writer = HFMA2_MMA | 11 |
| reader = DMMA; writer = RedirectedFP64 | 11 |
| reader = DMMA; writer = Clmad | 13 |
| reader = DMMA; writer = IMMA_88 | 14 |
| reader = DMMA; writer = MMA_1x_collect | 16 |
| reader = DMMA; writer = MMA_2x_collect | 24 |
| reader = DMMA; writer = DMMA | 26 |
| reader = DMMA; writer = Cbu | 1 |
| reader = DMMA; writer = Decoupled | 1 |
| reader = DMMA; writer = DecoupledAgu | 1 |
| reader = DMMA; writer = _ | not allowed |
| reader = Cbu \| Decoupled; writer = CoupledAlu | 4 |
| reader = Cbu \| Decoupled; writer = CoupledDisp64 | 4 |
| reader = Cbu \| Decoupled; writer = CoupledFMA | 4 |
| reader = Cbu \| Decoupled; writer = IMADWideWriteDL | 4 |
| reader = Cbu \| Decoupled; writer = IMADWideWriteDH | 4 |
| reader = Cbu \| Decoupled; writer = FP16 | 4 |
| reader = Cbu \| Decoupled; writer = FP16_Alu | 4 |
| reader = Cbu \| Decoupled; writer = FP16_F32 | 4 |
| reader = Cbu \| Decoupled; writer = HFMA2_MMA | 6 |
| reader = Cbu \| Decoupled; writer = RedirectedFP64 | 6 |
| reader = Cbu \| Decoupled; writer = Clmad | 8 |
| reader = Cbu \| Decoupled; writer = IMMA_88 | 11 |
| reader = Cbu \| Decoupled; writer = MMA_1x_collect | 14 |
| reader = Cbu \| Decoupled; writer = MMA_2x_collect | 22 |
| reader = Cbu \| Decoupled; writer = DMMA | 23 |
| reader = Cbu \| Decoupled; writer = Cbu | 1 |
| reader = Cbu \| Decoupled; writer = Decoupled | 1 |
| reader = Cbu \| Decoupled; writer = DecoupledAgu | 1 |
| reader = Cbu \| Decoupled; writer = _ | not allowed |
| reader = DecoupledAgu; writer = CoupledAlu | 5 |
| reader = DecoupledAgu; writer = CoupledDisp64 | 5 |
| reader = DecoupledAgu; writer = CoupledFMA | 5 |
| reader = DecoupledAgu; writer = IMADWideWriteDL | 5 |
| reader = DecoupledAgu; writer = IMADWideWriteDH | 5 |
| reader = DecoupledAgu; writer = FP16 | 5 |
| reader = DecoupledAgu; writer = FP16_Alu | 5 |
| reader = DecoupledAgu; writer = FP16_F32 | 5 |
| reader = DecoupledAgu; writer = HFMA2_MMA | 7 |
| reader = DecoupledAgu; writer = RedirectedFP64 | 7 |
| reader = DecoupledAgu; writer = Clmad | 9 |
| reader = DecoupledAgu; writer = IMMA_88 | 12 |
| reader = DecoupledAgu; writer = MMA_1x_collect | 15 |
| reader = DecoupledAgu; writer = MMA_2x_collect | 23 |
| reader = DecoupledAgu; writer = DMMA | 24 |
| reader = DecoupledAgu; writer = Cbu | 1 |
| reader = DecoupledAgu; writer = Decoupled | 1 |
| reader = DecoupledAgu; writer = DecoupledAgu | 1 |
| reader = DecoupledAgu; writer = _ | not allowed |
| reader = CoupledDisp64 \| IMADWideWriteDL \| IMADWideWriteDH | not allowed |

### RegLatencySM80::write_after_write

| Case | Value |
|---|---|
| writer2 = CoupledAlu; writer1 = CoupledDisp64 | pred(has_pred, 1, 1) |
| writer2 = CoupledAlu; writer1 = CoupledAlu \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 | 1 |
| writer2 = CoupledAlu; writer1 = HFMA2_MMA \| RedirectedFP64 | pred(has_pred, 3, 3) |
| writer2 = CoupledAlu; writer1 = Clmad | pred(has_pred, 5, 3) |
| writer2 = CoupledAlu; writer1 = IMMA_88 | pred(has_pred, 8, 1) |
| writer2 = CoupledAlu; writer1 = MMA_1x_collect | pred(has_pred, 11, 1) |
| writer2 = CoupledAlu; writer1 = MMA_2x_collect | pred(has_pred, 19, 1) |
| writer2 = CoupledAlu; writer1 = DMMA | pred(has_pred, 20, 1) |
| writer2 = CoupledAlu; writer1 = Cbu | 1 |
| writer2 = CoupledAlu; writer1 = Decoupled | 1 |
| writer2 = CoupledAlu; writer1 = DecoupledAgu | 1 |
| writer2 = CoupledAlu; writer1 = _ | not allowed |
| writer2 = CoupledDisp64; writer1 = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 | 1 |
| writer2 = CoupledDisp64; writer1 = HFMA2_MMA \| RedirectedFP64 | pred(has_pred, 3, 1) |
| writer2 = CoupledDisp64; writer1 = Clmad | pred(has_pred, 5, 1) |
| writer2 = CoupledDisp64; writer1 = IMMA_88 | 8 |
| writer2 = CoupledDisp64; writer1 = MMA_1x_collect | 11 |
| writer2 = CoupledDisp64; writer1 = MMA_2x_collect | 19 |
| writer2 = CoupledDisp64; writer1 = DMMA | 20 |
| writer2 = CoupledDisp64; writer1 = Cbu | 1 |
| writer2 = CoupledDisp64; writer1 = Decoupled | 1 |
| writer2 = CoupledDisp64; writer1 = DecoupledAgu | 1 |
| writer2 = CoupledDisp64; writer1 = _ | not allowed |
| writer2 = CoupledFMA; writer1 = CoupledDisp64 | pred(has_pred, 1, 1) |
| writer2 = CoupledFMA; writer1 = CoupledAlu \| CoupledFMA \| IMADWideWriteDL \| FP16 \| FP16_Alu \| FP16_F32 | 1 |
| writer2 = CoupledFMA; writer1 = IMADWideWriteDH | pred(has_pred, 1, 1) |
| writer2 = CoupledFMA; writer1 = HFMA2_MMA \| RedirectedFP64 | pred(has_pred, 3, 3) |
| writer2 = CoupledFMA; writer1 = Clmad | pred(has_pred, 5, 3) |
| writer2 = CoupledFMA; writer1 = IMMA_88 | pred(has_pred, 8, 1) |
| writer2 = CoupledFMA; writer1 = MMA_1x_collect | pred(has_pred, 11, 1) |
| writer2 = CoupledFMA; writer1 = MMA_2x_collect | pred(has_pred, 19, 1) |
| writer2 = CoupledFMA; writer1 = DMMA | pred(has_pred, 20, 1) |
| writer2 = CoupledFMA; writer1 = Cbu | 1 |
| writer2 = CoupledFMA; writer1 = Decoupled | 1 |
| writer2 = CoupledFMA; writer1 = DecoupledAgu | 1 |
| writer2 = CoupledFMA; writer1 = _ | not allowed |
| writer2 = IMADWideWriteDL; writer1 = CoupledAlu | pred(has_pred, 1, 2) |
| writer2 = IMADWideWriteDL; writer1 = CoupledDisp64 | pred(has_pred, 1, 3) |
| writer2 = IMADWideWriteDL; writer1 = CoupledFMA | pred(has_pred, 1, 1) |
| writer2 = IMADWideWriteDL; writer1 = IMADWideWriteDL | 1 |
| writer2 = IMADWideWriteDL; writer1 = IMADWideWriteDH | pred(has_pred, 1, 1) |
| writer2 = IMADWideWriteDL; writer1 = FP16 \| FP16_Alu \| FP16_F32 | pred(has_pred, 1, 2) |
| writer2 = IMADWideWriteDL; writer1 = HFMA2_MMA \| RedirectedFP64 | pred(has_pred, 5, 3) |
| writer2 = IMADWideWriteDL; writer1 = Clmad | pred(has_pred, 5, 5) |
| writer2 = IMADWideWriteDL; writer1 = IMMA_88 | pred(has_pred, 8, 3) |
| writer2 = IMADWideWriteDL; writer1 = MMA_1x_collect | pred(has_pred, 11, 3) |
| writer2 = IMADWideWriteDL; writer1 = MMA_2x_collect | pred(has_pred, 19, 3) |
| writer2 = IMADWideWriteDL; writer1 = DMMA | pred(has_pred, 20, 3) |
| writer2 = IMADWideWriteDL; writer1 = Cbu | 1 |
| writer2 = IMADWideWriteDL; writer1 = Decoupled | 1 |
| writer2 = IMADWideWriteDL; writer1 = DecoupledAgu | 1 |
| writer2 = IMADWideWriteDL; writer1 = _ | not allowed |
| writer2 = IMADWideWriteDH; writer1 = CoupledAlu | 1 |
| writer2 = IMADWideWriteDH; writer1 = CoupledDisp64 | pred(has_pred, 1, 1) |
| writer2 = IMADWideWriteDH; writer1 = CoupledFMA | 1 |
| writer2 = IMADWideWriteDH; writer1 = IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 | 1 |
| writer2 = IMADWideWriteDH; writer1 = HFMA2_MMA \| RedirectedFP64 | pred(has_pred, 5, 1) |
| writer2 = IMADWideWriteDH; writer1 = Clmad | pred(has_pred, 5, 3) |
| writer2 = IMADWideWriteDH; writer1 = IMMA_88 | pred(has_pred, 8, 1) |
| writer2 = IMADWideWriteDH; writer1 = MMA_1x_collect | pred(has_pred, 11, 1) |
| writer2 = IMADWideWriteDH; writer1 = MMA_2x_collect | pred(has_pred, 19, 1) |
| writer2 = IMADWideWriteDH; writer1 = DMMA | pred(has_pred, 20, 1) |
| writer2 = IMADWideWriteDH; writer1 = Cbu | 1 |
| writer2 = IMADWideWriteDH; writer1 = Decoupled | 1 |
| writer2 = IMADWideWriteDH; writer1 = DecoupledAgu | 1 |
| writer2 = IMADWideWriteDH; writer1 = _ | not allowed |
| writer2 = FP16 \| FP16_Alu; writer1 = CoupledAlu | 1 |
| writer2 = FP16 \| FP16_Alu; writer1 = CoupledDisp64 | pred(has_pred, 1, 1) |
| writer2 = FP16 \| FP16_Alu; writer1 = CoupledFMA | 1 |
| writer2 = FP16 \| FP16_Alu; writer1 = IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 | 1 |
| writer2 = FP16 \| FP16_Alu; writer1 = HFMA2_MMA \| RedirectedFP64 | pred(has_pred, 3, 3) |
| writer2 = FP16 \| FP16_Alu; writer1 = Clmad | pred(has_pred, 5, 3) |
| writer2 = FP16 \| FP16_Alu; writer1 = IMMA_88 | pred(has_pred, 8, 1) |
| writer2 = FP16 \| FP16_Alu; writer1 = MMA_1x_collect | pred(has_pred, 11, 1) |
| writer2 = FP16 \| FP16_Alu; writer1 = MMA_2x_collect | pred(has_pred, 19, 1) |
| writer2 = FP16 \| FP16_Alu; writer1 = DMMA | pred(has_pred, 20, 1) |
| writer2 = FP16 \| FP16_Alu; writer1 = Cbu | 1 |
| writer2 = FP16 \| FP16_Alu; writer1 = Decoupled | 1 |
| writer2 = FP16 \| FP16_Alu; writer1 = DecoupledAgu | 1 |
| writer2 = FP16 \| FP16_Alu; writer1 = _ | not allowed |
| writer2 = FP16_F32; writer1 = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 | 1 |
| writer2 = FP16_F32; writer1 = HFMA2_MMA \| RedirectedFP64 | pred(has_pred, 3, 2) |
| writer2 = FP16_F32; writer1 = Clmad | pred(has_pred, 5, 2) |
| writer2 = FP16_F32; writer1 = IMMA_88 | 8 |
| writer2 = FP16_F32; writer1 = MMA_1x_collect | 11 |
| writer2 = FP16_F32; writer1 = MMA_2x_collect | 19 |
| writer2 = FP16_F32; writer1 = DMMA | 20 |
| writer2 = FP16_F32; writer1 = Cbu | 1 |
| writer2 = FP16_F32; writer1 = Decoupled | 1 |
| writer2 = FP16_F32; writer1 = DecoupledAgu | 1 |
| writer2 = FP16_F32; writer1 = _ | not allowed |
| writer2 = HFMA2_MMA; writer1 = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 | 1 |
| writer2 = HFMA2_MMA; writer1 = HFMA2_MMA | 2 |
| writer2 = HFMA2_MMA; writer1 = RedirectedFP64 | 3 |
| writer2 = HFMA2_MMA; writer1 = Clmad | pred(has_pred, 5, 1) |
| writer2 = HFMA2_MMA; writer1 = IMMA_88 | 8 |
| writer2 = HFMA2_MMA; writer1 = MMA_1x_collect | 11 |
| writer2 = HFMA2_MMA; writer1 = MMA_2x_collect | 19 |
| writer2 = HFMA2_MMA; writer1 = DMMA | 20 |
| writer2 = HFMA2_MMA; writer1 = Cbu | 1 |
| writer2 = HFMA2_MMA; writer1 = Decoupled | 1 |
| writer2 = HFMA2_MMA; writer1 = DecoupledAgu | 1 |
| writer2 = HFMA2_MMA; writer1 = _ | not allowed |
| writer2 = RedirectedFP64; writer1 = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 | 1 |
| writer2 = RedirectedFP64; writer1 = HFMA2_MMA | 2 |
| writer2 = RedirectedFP64; writer1 = RedirectedFP64 | 2 |
| writer2 = RedirectedFP64; writer1 = Clmad | pred(has_pred, 4, 2) |
| writer2 = RedirectedFP64; writer1 = IMMA_88 | 7 |
| writer2 = RedirectedFP64; writer1 = MMA_1x_collect | 10 |
| writer2 = RedirectedFP64; writer1 = MMA_2x_collect | 18 |
| writer2 = RedirectedFP64; writer1 = DMMA | 19 |
| writer2 = RedirectedFP64; writer1 = Cbu | 1 |
| writer2 = RedirectedFP64; writer1 = Decoupled | 1 |
| writer2 = RedirectedFP64; writer1 = DecoupledAgu | 1 |
| writer2 = RedirectedFP64; writer1 = _ | not allowed |
| writer2 = Clmad; writer1 = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 \| HFMA2_MMA \| RedirectedFP64 \| Clmad | 2 |
| writer2 = Clmad; writer1 = IMMA_88 | 7 |
| writer2 = Clmad; writer1 = MMA_1x_collect | 10 |
| writer2 = Clmad; writer1 = MMA_2x_collect | 18 |
| writer2 = Clmad; writer1 = DMMA | 19 |
| writer2 = Clmad; writer1 = Cbu | 1 |
| writer2 = Clmad; writer1 = Decoupled | 1 |
| writer2 = Clmad; writer1 = DecoupledAgu | 1 |
| writer2 = Clmad; writer1 = _ | not allowed |
| writer2 = IMMA_88 \| MMA_1x_collect; writer1 = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 \| HFMA2_MMA \| RedirectedFP64 \| Clmad | 2 |
| writer2 = IMMA_88 \| MMA_1x_collect; writer1 = IMMA_88 | 4 |
| writer2 = IMMA_88 \| MMA_1x_collect; writer1 = MMA_1x_collect | 8 |
| writer2 = IMMA_88 \| MMA_1x_collect; writer1 = MMA_2x_collect | 16 |
| writer2 = IMMA_88 \| MMA_1x_collect; writer1 = DMMA | 17 |
| writer2 = IMMA_88 \| MMA_1x_collect; writer1 = Cbu | 1 |
| writer2 = IMMA_88 \| MMA_1x_collect; writer1 = Decoupled | 1 |
| writer2 = IMMA_88 \| MMA_1x_collect; writer1 = DecoupledAgu | 1 |
| writer2 = IMMA_88 \| MMA_1x_collect; writer1 = _ | not allowed |
| writer2 = MMA_2x_collect \| DMMA; writer1 = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 \| HFMA2_MMA \| RedirectedFP64 \| Clmad | 2 |
| writer2 = MMA_2x_collect \| DMMA; writer1 = IMMA_88 | 4 |
| writer2 = MMA_2x_collect \| DMMA; writer1 = MMA_1x_collect | 8 |
| writer2 = MMA_2x_collect \| DMMA; writer1 = MMA_2x_collect | 16 |
| writer2 = MMA_2x_collect \| DMMA; writer1 = DMMA | 16 |
| writer2 = MMA_2x_collect \| DMMA; writer1 = Cbu | 1 |
| writer2 = MMA_2x_collect \| DMMA; writer1 = Decoupled | 1 |
| writer2 = MMA_2x_collect \| DMMA; writer1 = DecoupledAgu | 1 |
| writer2 = MMA_2x_collect \| DMMA; writer1 = _ | not allowed |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 | pred(has_pred, 1, 5) |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = HFMA2_MMA \| RedirectedFP64 | pred(has_pred, 1, 9) |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = Clmad | pred(has_pred, 1, 11) |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = IMMA_88 | pred(has_pred, 7, 6) |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = MMA_1x_collect | pred(has_pred, 10, 5) |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = MMA_2x_collect | pred(has_pred, 18, 5) |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = DMMA | pred(has_pred, 19, 6) |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = Cbu | 1 |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = Decoupled | 1 |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = DecoupledAgu | 1 |
| writer2 = Cbu \| Decoupled \| DecoupledAgu; writer1 = _ | not allowed |
| writer2 = _ | not allowed |

### RegLatencySM80::write_after_read

| Case | Value |
|---|---|
| writer = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 \| HFMA2_MMA; reader = MMA_2x_collect | 7 |
| writer = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideWriteDL \| IMADWideWriteDH \| FP16 \| FP16_Alu \| FP16_F32 \| HFMA2_MMA; reader = _ | 1 |
| writer = RedirectedFP64 | 1 |
| writer = Clmad \| IMMA_88 \| MMA_1x_collect \| MMA_2x_collect \| DMMA \| Decoupled \| DecoupledAgu; reader = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideReadAB \| IMADWideReadCL \| IMADWideReadCH \| FP16 \| FP16_Alu \| FP16_F32 \| HFMA2_MMA | 2 |
| writer = Clmad \| IMMA_88 \| MMA_1x_collect \| MMA_2x_collect \| DMMA \| Decoupled \| DecoupledAgu; reader = _ | 1 |
| writer = Cbu; reader = CoupledAlu \| CoupledDisp64 \| CoupledFMA \| IMADWideReadAB \| IMADWideReadCL \| IMADWideReadCH \| FP16 \| FP16_Alu \| FP16_F32 \| HFMA2_MMA | 2 |
| writer = Cbu; reader = MMA_2x_collect | 7 |
| writer = Cbu; reader = _ | 1 |
| writer = _ | not allowed |

### PredLatencySM80::op_category

| Case | Value |
|---|---|
| op = Atom(_) | Decoupled |
| op = Bra(_) | Decoupled |
| op = DSetP(_) | RedirectedFP64 |
| op = FMnMx(_) \| FSetP(_) | Coupled |
| op = HFma2(_) | FP16 |
| op = HMnMx2(_) | FP16 |
| op = HSetP2(_) | FP16 |
| op = IAdd3(_) | Coupled |
| op = IAdd3X(_) | Coupled |
| op = IMad(_) | FMA |
| op = IMad64(_) | FMA |
| op = IMnMx(_) | Coupled |
| op = IMul(_) | FMA |
| op = Ipa(_) | Decoupled |
| op = ISetP(_) | Coupled |
| op = Ld(_) | Decoupled |
| op = Lea(_) \| LeaX(_) | Coupled |
| op = PixLd(_) | Decoupled |
| op = PLop3(_) | Coupled |
| op = PSetP(_) | Coupled |
| op = R2UR(_) | Decoupled |
| op = Sel(_) | Coupled |
| op = Shfl(_) | Decoupled |
| op = SuLd(_) | Decoupled |
| op = SuSt(_) | Decoupled |
| op = Tex(_) | Decoupled |
| op = Tld(_) | Decoupled |
| op = Tld4(_) | Decoupled |
| op = Tmml(_) | Decoupled |
| op = Txd(_) | Decoupled |
| op = Txq(_) | Decoupled |
| op = Vote(_) | Disp_Alu |
| op = Match(_) | Decoupled |
| op = _ | not allowed |

### PredLatencySM80::pred_read_after_write

| Case | Value |
|---|---|
| reader = Disp_Alu; writer = Disp_Alu \| Coupled \| FMA \| FP16 | 13 |
| reader = Disp_Alu; writer = HFMA2_MMA \| RedirectedFP64 | 14 |
| reader = Disp_Alu; writer = Decoupled | 1 |
| reader = Disp_Alu; writer = _ | not allowed |
| reader = Coupled; writer = Disp_Alu \| Coupled | 4 |
| reader = Coupled; writer = FMA \| FP16 | 5 |
| reader = Coupled; writer = HFMA2_MMA \| RedirectedFP64 | 6 |
| reader = Coupled; writer = Decoupled | 1 |
| reader = Coupled; writer = _ | not allowed |
| reader = FMA; writer = Disp_Alu \| Coupled | 5 |
| reader = FMA; writer = FMA | 4 |
| reader = FMA; writer = FP16 | 5 |
| reader = FMA; writer = HFMA2_MMA \| RedirectedFP64 | 6 |
| reader = FMA; writer = Decoupled | 1 |
| reader = FMA; writer = _ | not allowed |
| reader = HFMA2_MMA \| RedirectedFP64; writer = Disp_Alu \| Coupled \| FMA \| FP16 | 13 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = HFMA2_MMA \| RedirectedFP64 | 6 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = Decoupled | 1 |
| reader = HFMA2_MMA \| RedirectedFP64; writer = _ | not allowed |
| reader = Decoupled \| Guard; writer = Disp_Alu \| Coupled \| FMA \| FP16 | 13 |
| reader = Decoupled \| Guard; writer = HFMA2_MMA \| RedirectedFP64 | 14 |
| reader = Decoupled \| Guard; writer = Decoupled | 1 |
| reader = Decoupled \| Guard; writer = _ | not allowed |
| reader = _ | not allowed |

### PredLatencySM80::pred_write_after_write

| Case | Value |
|---|---|
| writer2 = Disp_Alu \| Coupled \| FMA; writer1 = Disp_Alu \| Coupled \| FMA \| FP16 | 1 |
| writer2 = Disp_Alu \| Coupled \| FMA; writer1 = HFMA2_MMA \| RedirectedFP64 | 2 |
| writer2 = Disp_Alu \| Coupled \| FMA; writer1 = Decoupled | 1 |
| writer2 = Disp_Alu \| Coupled \| FMA; writer1 = _ | not allowed |
| writer2 = FP16; writer1 = Disp_Alu \| Coupled \| FMA | pred(has_pred, 2, 7) |
| writer2 = FP16; writer1 = FP16 | 1 |
| writer2 = FP16; writer1 = HFMA2_MMA \| RedirectedFP64 | pred(has_pred, 2, 8) |
| writer2 = FP16; writer1 = Decoupled | 1 |
| writer2 = FP16; writer1 = _ | not allowed |
| writer2 = HFMA2_MMA \| RedirectedFP64; writer1 = Disp_Alu \| Coupled \| FMA \| FP16 | pred(has_pred, 2, 5) |
| writer2 = HFMA2_MMA \| RedirectedFP64; writer1 = HFMA2_MMA \| RedirectedFP64 \| Decoupled | 1 |
| writer2 = HFMA2_MMA \| RedirectedFP64; writer1 = _ | not allowed |
| writer2 = Decoupled; writer1 = Disp_Alu \| Coupled \| FMA | pred(has_pred, 2, 10) |
| writer2 = Decoupled; writer1 = FP16 | pred(has_pred, 1, 11) |
| writer2 = Decoupled; writer1 = HFMA2_MMA \| RedirectedFP64 | pred(has_pred, 1, 12) |
| writer2 = Decoupled; writer1 = Decoupled | 1 |
| writer2 = Decoupled; writer1 = _ | not allowed |
| writer2 = _ | not allowed |

### PredLatencySM80::pred_write_after_read

| Case | Value |
|---|---|
| any reader, any writer | 1 |

### URegLatencySM80::op_category

| Case | Value |
|---|---|
| op = BMsk(_) | vcoupled |
| op = BRev(_) | vcoupled |
| op = Flo(_) | vdecoupled |
| op = IAdd3(_) \| IAdd3X(_) | vcoupled |
| op = IAbs(_) | vcoupled |
| op = IDp4(_) | vcoupled |
| op = IMnMx(_) | vcoupled |
| op = IMad(_) | vcoupled |
| op = IMad64(_) | vcoupled |
| op = ISetP(_) | vcoupled |
| op = ALd(_) \| ASt(_) \| Ld(_) \| Ldsm(_) \| St(_) \| Atom(_) | vdecoupled |
| op = SuLd(_) \| SuSt(_) \| SuAtom(_) | vdecoupled |
| op = Ldc(_) | if uniform_op { Uldc } else { vdecoupled } |
| op = Ldcg(_) | Uldc |
| op = Lea(_) | vcoupled |
| op = LeaX(_) | vcoupled |
| op = Lop2(_) \| Lop3(_) | vcoupled |
| op = MuFu(_) | vdecoupled |
| op = Mov(_) | if uniform_op { Umov } else { vcoupled } |
| op = PLop3(_) | vcoupled |
| op = PopC(_) | vdecoupled |
| op = Prmt(_) | vcoupled |
| op = PSetP(_) | vcoupled |
| op = Sel(_) | vcoupled |
| op = Sgxt(_) | vcoupled |
| op = Shf(_) | vcoupled |
| op = Shfl(_) | vdecoupled |
| op = I2F(_) | vdecoupled |
| op = F2I(_) | vdecoupled |
| op = F2F(_) | vdecoupled |
| op = R2UR(_) \| Redux(_), as writer | ToUr (not allowed as uniform reader) |
| op = S2R(_) (S2UR), as writer | ToUr (not allowed as uniform reader) |
| op = Vote(_) | VoteU |
| op = FRnd(_) | vdecoupled |
| op = F2FP(_) \| FAdd(_) \| FMul(_) \| FFma(_) \| FSet(_) \| FSetP(_) \| FMnMx(_) \| HAdd2(_) \| HMul2(_) \| HSet2(_) \| HFma2(_) \| HMnMx2(_) \| HSetP2(_) | vcoupled |
| op = DMul(_) \| DFma(_) \| DAdd(_) \| DSetP(_) | vdecoupled |
| op = _ | not allowed |

### URegLatencySM80::read_after_write

| Case | Value |
|---|---|
| reader = Coupled; writer = ToUr | 1 |
| reader = Coupled; writer = Udp | 6 |
| reader = Coupled; writer = Uldc | 2 |
| reader = Coupled; writer = Umov | 2 |
| reader = Coupled; writer = VoteU | 2 |
| reader = Coupled; writer = _ | not allowed |
| reader = Decoupled; writer = ToUr | 1 |
| reader = Decoupled; writer = Udp | 9 |
| reader = Decoupled; writer = Uldc | 2 |
| reader = Decoupled; writer = Umov | 2 |
| reader = Decoupled; writer = VoteU | 2 |
| reader = Decoupled; writer = _ | not allowed |
| reader = Cbu; writer = ToUr | 1 |
| reader = Cbu; writer = Udp | 10 |
| reader = Cbu; writer = Uldc | 3 |
| reader = Cbu; writer = Umov | 3 |
| reader = Cbu; writer = VoteU | 3 |
| reader = Cbu; writer = _ | not allowed |
| reader = CoupledBindless \| DecoupledBindless \| Uldc; writer = ToUr | 1 |
| reader = CoupledBindless \| DecoupledBindless \| Uldc; writer = Udp | 12 |
| reader = CoupledBindless \| DecoupledBindless \| Uldc; writer = Uldc | 5 |
| reader = CoupledBindless \| DecoupledBindless \| Uldc; writer = Umov | 5 |
| reader = CoupledBindless \| DecoupledBindless \| Uldc; writer = VoteU | 5 |
| reader = CoupledBindless \| DecoupledBindless \| Uldc; writer = _ | not allowed |
| reader = Udp; writer = ToUr | 1 |
| reader = Udp; writer = Udp | 4 |
| reader = Udp; writer = Uldc | 2 |
| reader = Udp; writer = Umov | 2 |
| reader = Udp; writer = VoteU | 2 |
| reader = Udp; writer = _ | not allowed |
| reader = Umov \| VoteU; writer = ToUr | 1 |
| reader = Umov \| VoteU; writer = Udp | 7 |
| reader = Umov \| VoteU; writer = Uldc | 2 |
| reader = Umov \| VoteU; writer = Umov | 2 |
| reader = Umov \| VoteU; writer = VoteU | 2 |
| reader = Umov \| VoteU; writer = _ | not allowed |
| reader = _ | not allowed |

### URegLatencySM80::write_after_write

| Case | Value |
|---|---|
| writer2 = ToUr; writer1 = ToUr | 1 |
| writer2 = ToUr; writer1 = Udp | pred(has_pred, 4, 7) |
| writer2 = ToUr; writer1 = Uldc \| Umov \| VoteU | 4 |
| writer2 = ToUr; writer1 = _ | not allowed |
| writer2 = Udp; writer1 = ToUr \| Udp \| Uldc \| Umov \| VoteU | 1 |
| writer2 = Udp; writer1 = _ | not allowed |
| writer2 = Uldc \| Umov \| VoteU; writer1 = ToUr | 1 |
| writer2 = Uldc \| Umov \| VoteU; writer1 = Udp | 7 |
| writer2 = Uldc \| Umov \| VoteU; writer1 = Uldc \| Umov \| VoteU | 1 |
| writer2 = Uldc \| Umov \| VoteU; writer1 = _ | not allowed |
| writer2 = _ | not allowed |

### URegLatencySM80::write_after_read

| Case | Value |
|---|---|
| writer = ToUr \| Udp; reader = Coupled \| Decoupled \| Cbu \| CoupledBindless \| DecoupledBindless \| Rpcmov_64 \| Udp \| Uldc \| Umov | 1 |
| writer = ToUr \| Udp; reader = _ | not allowed |
| writer = Uldc \| Umov \| VoteU; reader = Coupled \| Decoupled \| Cbu \| CoupledBindless \| DecoupledBindless \| Rpcmov_64 \| Uldc \| Umov | 1 |
| writer = Uldc \| Umov \| VoteU; reader = Udp | 3 |
| writer = Uldc \| Umov \| VoteU; reader = _ | not allowed |
| writer = _ | not allowed |

### UPredLatencySM80::op_category

| Case | Value |
|---|---|
| op = BMsk(_) \| BRev(_) \| Flo(_) \| IAdd3(_) \| IAdd3X(_) \| IMad(_) \| ISetP(_) \| Lea(_) \| LeaX(_) \| Lop3(_) \| Mov(_) | Udp |
| op = Bra(_) | Bra_Jmp |
| op = Ldcg(_) \| Ldc(_) | Uldc_Mma |
| op = PLop3(_) | if uniform_op { Udp } else { Coupled } |
| op = PSetP(_) | if uniform_op { Udp } else { Coupled } |
| op = Sel(_) | if uniform_op { Udp } else { Coupled } |
| op = Vote(_) | VoteU if the instruction is uniform, otherwise not allowed |
| op = _ | not allowed |

### UPredLatencySM80::pred_read_after_write

| Case | Value |
|---|---|
| reader = Coupled; writer = Udp | 6 |
| reader = Coupled; writer = VoteU | 1 |
| reader = Coupled; writer = _ | not allowed |
| reader = Udp; writer = Udp | 4 |
| reader = Udp; writer = VoteU | 1 |
| reader = Udp; writer = _ | not allowed |
| reader = UGuard; writer = Udp | 11 |
| reader = UGuard; writer = VoteU | 5 |
| reader = UGuard; writer = _ | not allowed |
| reader = Bra_Jmp; writer = Udp | 9 |
| reader = Bra_Jmp; writer = VoteU | 2 |
| reader = Bra_Jmp; writer = _ | not allowed |
| reader = Uldc_Mma; writer = Udp | 11 |
| reader = Uldc_Mma; writer = VoteU | 5 |
| reader = Uldc_Mma; writer = _ | not allowed |
| reader = _ | not allowed |

### UPredLatencySM80::pred_write_after_write

| Case | Value |
|---|---|
| writer2 = Udp; writer1 = Udp | 1 |
| writer2 = Udp; writer1 = VoteU | 1 |
| writer2 = Udp; writer1 = _ | not allowed |
| writer2 = VoteU; writer1 = Udp | 7 |
| writer2 = VoteU; writer1 = VoteU | 1 |
| writer2 = VoteU; writer1 = _ | not allowed |
| writer2 = _ | not allowed |

### UPredLatencySM80::pred_write_after_read

| Case | Value |
|---|---|
| writer = Udp; reader = Coupled \| Udp \| UGuard \| Bra_Jmp \| Uldc_Mma | 1 |
| writer = Udp; reader = _ | not allowed |
| writer = VoteU; reader = Coupled \| Udp | 2 |
| writer = VoteU; reader = UGuard \| Bra_Jmp \| Uldc_Mma | 1 |
| writer = VoteU; reader = _ | not allowed |
| writer = _ | not allowed |

### SM80Latency::needs_scoreboards

| Case | Value |
|---|---|
| instruction is uniform; URegLatencySM80::op_category(op, as writer) = ToUr | true |
| instruction is uniform; any other category | false |
| not uniform; RegLatencySM80::op_category(op, as writer) = RedirectedFP64 \| Clmad \| IMMA_88 \| MMA_1x_collect \| MMA_2x_collect \| DMMA \| Cbu \| Decoupled \| DecoupledAgu | true |
| not uniform; any other category | false |

### SM80Latency::raw

| Case | Value |
|---|---|
| dst_file = GPR; read = Some(op) | op_category(op, true, src_idx) |
| dst_file = GPR; read = None | RedirectedFP64 |
| dst_file = UGPR; read = Some(op) | op_category(op, true, src_idx) |
| dst_file = UGPR; read = None | Uldc |
| dst_file = Pred; read = Some(op) | op_category(op) |
| dst_file = Pred; read = None | RedirectedFP64 |
| dst_file = UPred; read = Some(op) | op_category(op) |
| dst_file = UPred; read = None | UGuard |
| dst_file = Bar | 0 |
| dst_file = _ | not allowed |

### SM80Latency::war

| Case | Value |
|---|---|
| dst_file = GPR | let write_latency = op_category(write, false, dst_idx); let read_latency = op_category(read, true, src_idx); write_after_read(read_latency, write_latency) |
| dst_file = UGPR | let write_latency = op_category(write, false, dst_idx); let read_latency = op_category(read, true, src_idx); write_after_read(read_latency, write_latency) |
| dst_file = Pred | let write_latency = op_category(write); let read_latency = op_category(read); pred_write_after_read( read_latency, write_latency, ) |
| dst_file = UPred | let write_latency = op_category(write); let read_latency = op_category(read); pred_write_after_read( read_latency, write_latency, ) |
| dst_file = _ | not allowed |

### SM80Latency::waw

| Case | Value |
|---|---|
| dst_file = GPR | let write1_latency = op_category(a, false, a_dst_idx); let write2_latency = op_category(b, false, b_dst_idx); write_after_write( write1_latency, write2_latency, a_op_pred, ) |
| dst_file = UGPR | let write1_latency = op_category(a, false, a_dst_idx); let write2_latency = op_category(b, false, b_dst_idx); write_after_write( write1_latency, write2_latency, a_op_pred, ) |
| dst_file = Pred | let write1_latency = op_category(a); let write2_latency = op_category(b); pred_write_after_write( write1_latency, write2_latency, a_op_pred, ) |
| dst_file = UPred | let write1_latency = op_category(a); let write2_latency = op_category(b); pred_write_after_write( write1_latency, write2_latency, ) |
| dst_file = _ | not allowed |

## Blackwell (SM 10.0 and 12.x) category assignment

### op_reg_latency

| Case | Value |
|---|---|
| op = IMad(_) \| IMul(_) | Fma |
| op = IMad64(_), as reader of source 0 or 1 | ImadWideReadAb |
| op = IMad64(_), as reader of source 2 | ImadWideReadCl |
| op = IMad64(_), as reader of any other source | not allowed |
| op = IMad64(_), as writer | ImadWideWriteDh |
| op = PopC(_) | Decoupled |
| op = IAdd3(_) \| IAdd3X(_) | Alu |
| op = BMsk(_) | Alu |
| op = Sgxt(_) | Alu |
| op = Lop3(_) | Alu |
| op = Flo(_) | Decoupled |
| op = ISetP(_) | Dualalu |
| op = IAbs(_) | Alu |
| op = Lea(_) | Alu |
| op = LeaX(_) | Alu |
| op = IMnMx(_) | Dualalu |
| op = I2I(_) | Alu |
| op = Shf(_) | Alu |
| op = F2FP(_) | Alu |
| op = FFma(_) | Fma |
| op = FAdd(_) | Fma |
| op = FMul(_) | Fma |
| op = FMnMx(_) | Dualalu |
| op = FSwzAdd(_) | Fma |
| op = FSet(_) | Dualalu |
| op = FSetP(_) | Dualalu |
| op = DAdd(_) \| DFma(_) \| DMul(_) \| DSetP(_) | RedirectedFp64 |
| op = DMnMx(_) | RedirectedFp64 |
| op = HAdd2(hadd2) | if hadd2.f32 { Fp16F32 } else { Fp16 } |
| op = HFma2(_) \| HMul2(_) | Fp16 |
| op = HSet2(_) \| HSetP2(_) \| HMnMx2(_) | Fp16Alu |
| op = Hmma(_) | Hmma |
| op = Ipa(_) | DecoupledAgu |
| op = MuFu(_) | Decoupled |
| op = F2F(_) | Decoupled |
| op = F2I(_) | Decoupled |
| op = I2F(_) | Decoupled |
| op = FRnd(_) | Decoupled |
| op = AL2P(_) | Decoupled |
| op = Mov(_) | Dualalu |
| op = Movm(_) | DecoupledAgu |
| op = Sel(_) | Dualalu |
| op = BRev(_) | Decoupled |
| op = PLop3(_) | Alu |
| op = Prmt(_) | Alu |
| op = Nop(_) | Disp64 |
| op = Vote(_) | Dualalu |
| op = Match(_) | Decoupled |
| op = S2R(_) | DecoupledAgu |
| op = R2UR(_) | Alu |
| op = Redux(_), as reader | Decoupled (not allowed as GPR writer) |
| op = CS2R(cs2r) | if cs2r.dst.comps() == 2 { Disp64 } else { Dualalu } |
| op = BMov(bmov); bmov.dst = Reg(_) | Branch |
| op = BMov(bmov); bmov.dst = _ | Branch |
| op = Bar(_) | DecoupledAgu |
| op = Imma(_) | Imma |
| op = IDp4(_) | Fma |
| op = BClear(_) | Decoupled |
| op = Bra(_) | Decoupled |
| op = BSSy(_) | Decoupled |
| op = Kill(_) | Decoupled |
| op = Exit(_) | Decoupled |
| op = BSync(_) | Decoupled |
| op = Tex(_) | Decoupled |
| op = Tld(_) | Decoupled |
| op = Tld4(_) | Decoupled |
| op = Tmml(_) | Decoupled |
| op = Txd(_) | Decoupled |
| op = Txq(_) | Decoupled |
| op = Ldc(_) | Decoupled |
| op = ALd(_) | DecoupledAgu |
| op = ASt(_) | DecoupledAgu |
| op = Out(_) | DecoupledAgu |
| op = OutFinal(_) | DecoupledAgu |
| op = Ld(_) | DecoupledAgu |
| op = St(_) | DecoupledAgu |
| op = Atom(_) | DecoupledAgu |
| op = CCtl(_) | DecoupledAgu |
| op = MemBar(_) | Decoupled |
| op = SuLd(_) | Decoupled |
| op = SuSt(_) | Decoupled |
| op = SuAtom(_) | Decoupled |
| op = PixLd(_) | DecoupledAgu |
| op = Isberd(_) | DecoupledAgu |
| op = Isbewr(_) | DecoupledAgu |
| op = LdTram(_) | DecoupledAgu |
| op = Shfl(_) | DecoupledAgu |
| op = Ldsm(_) | DecoupledAgu |
| op = Nanosleep(_) | Decoupled |
| op = TtuOpen(_) \| TtuGo(_) \| TtuLd(_) \| TtuSt(_) | DecoupledAgu |
| op = TtuMacroFuse(_) | Alu |
| op = x | not allowed |

### op_pred_latency

| Case | Value |
|---|---|
| op = Atom(_) | Decoupled |
| op = Bra(_) | Decoupled |
| op = DSetP(_) | RedirectedFp64 |
| op = FMnMx(_) \| FSetP(_) | Dualalu |
| op = HFma2(_) | Fp16 |
| op = HMnMx2(_) | Fp16 |
| op = HSetP2(_) | Fp16 |
| op = IAdd3(_) | Coupled |
| op = IAdd3X(_) | Coupled |
| op = IMad(_) | Fma |
| op = IMad64(_) | Fma |
| op = IMnMx(_) | Dualalu |
| op = IMul(_) | Fma |
| op = Ipa(_) | Decoupled |
| op = ISetP(_) | Dualalu |
| op = Ld(_) | Decoupled |
| op = Lea(_) \| LeaX(_) | Coupled |
| op = PixLd(_) | Decoupled |
| op = PLop3(_) | Coupled |
| op = PSetP(_) | Coupled |
| op = R2UR(_) | R2Ur |
| op = Sel(_) | Dualalu |
| op = Shfl(_) | Decoupled |
| op = SuLd(_) | Decoupled |
| op = SuSt(_) | Decoupled |
| op = Tex(_) | Decoupled |
| op = Tld(_) | Decoupled |
| op = Tld4(_) | Decoupled |
| op = Tmml(_) | Decoupled |
| op = Txd(_) | Decoupled |
| op = Txq(_) | Decoupled |
| op = Vote(_) | DispDualAlu |
| op = Match(_) | Decoupled |
| op = _ | not allowed |

### op_ureg_latency

| Case | Value |
|---|---|
| op = BMsk(_) | coupled |
| op = BRev(_) | decoupled |
| op = Flo(_) | decoupled |
| op = IAdd3(_) \| IAdd3X(_) | coupled |
| op = IAbs(_) | coupled |
| op = IDp4(_) | coupled |
| op = IMnMx(_) | coupled |
| op = IMad(_) | coupled |
| op = IMad64(_) | coupled |
| op = ISetP(_) | coupled |
| op = ALd(_) \| ASt(_) \| Ld(_) \| Ldsm(_) \| St(_) \| Atom(_) | decoupled |
| op = SuLd(_) \| SuSt(_) \| SuAtom(_) | decoupled |
| op = Ldcg(_) | ToUr |
| op = Ldc(_) | if uniform_op { ToUr } else { decoupled } |
| op = Lea(_) | coupled |
| op = LeaX(_) | coupled |
| op = Lop2(_) \| Lop3(_) | coupled |
| op = MuFu(_) | decoupled |
| op = Mov(_) | if uniform_op { Umov } else { coupled } |
| op = PLop3(_) | coupled |
| op = PopC(_) | if uniform_op { coupled } else { decoupled } |
| op = Prmt(_) | coupled |
| op = PSetP(_) | coupled |
| op = Sel(_) | coupled |
| op = Sgxt(_) | coupled |
| op = Shf(_) | coupled |
| op = Shfl(_) | decoupled |
| op = I2F(_) | decoupled |
| op = F2I(_) | decoupled |
| op = F2F(_) | decoupled |
| op = R2UR(_), as writer | R2Ur (not allowed as uniform reader) |
| op = Redux(_), as writer | ToUr (not allowed as uniform reader) |
| op = Vote(_) | Voteu |
| op = S2R(_) | ToUr |
| op = Tex(_) \| Tld(_) \| Tld4(_) \| Txq(_) | Tex |
| op = FRnd(_) | decoupled |
| op = F2FP(_) \| FAdd(_) \| FMul(_) \| FFma(_) \| FSet(_) \| FSetP(_) \| FMnMx(_) \| HAdd2(_) \| HMul2(_) \| HSet2(_) \| HFma2(_) \| HMnMx2(_) \| HSetP2(_) | coupled |
| op = DMul(_) \| DFma(_) \| DAdd(_) \| DSetP(_) | decoupled |
| op = _ | not allowed |

### op_upred_latency

| Case | Value |
|---|---|
| op = BMsk(_) \| BRev(_) \| Flo(_) \| IAdd3(_) \| IAdd3X(_) \| IMad(_) \| ISetP(_) \| Lea(_) \| LeaX(_) \| Lop3(_) \| Mov(_) | Udp |
| op = Bra(_) | BraJmp |
| op = Ldc(_) \| Ldcg(_) | UldcMma |
| op = PLop3(_) | if uniform_op { Udp } else { Coupled } |
| op = FSetP(_) | if uniform_op { Udp } else { Coupled } |
| op = PSetP(_) | if uniform_op { Udp } else { Coupled } |
| op = Sel(_) | if uniform_op { Udp } else { Coupled } |
| op = Vote(_) | Voteu if the instruction is uniform, otherwise not allowed |
| op = _ | not allowed |

### SM120Latency::needs_scoreboards

| Case | Value |
|---|---|
| instruction is uniform; op_ureg_latency(op, as writer) = Uldc \| ToUr \| Tex | true |
| instruction is uniform; any other category | false |
| not uniform; op_reg_latency(op, as writer) = Dmma \| Hmma \| RedirectedFp64 \| Branch \| Decoupled \| DecoupledAgu | true |
| not uniform; any other category | false |

### SM120Latency::latency_adjust

| Case | Value |
|---|---|
| first_latency = Hmma | 9 |
| first_latency = Imma | 7 |
| first_latency = _ | 0 |

### SM120Latency::raw

| Case | Value |
|---|---|
| dst_file = GPR; read = Some(op) | op_reg_latency(op, true, src_idx) |
| dst_file = GPR; read = None | RedirectedFp64 |
| dst_file = UGPR; read = Some(op) | op_ureg_latency(op, true, src_idx) |
| dst_file = UGPR; read = None | Uldc |
| dst_file = Pred; read = Some(op) | op_pred_latency(op) |
| dst_file = Pred; read = None | RedirectedFp64 |
| dst_file = UPred; read = Some(op) | op_upred_latency(op) |
| dst_file = UPred; read = None | UGuard |
| dst_file = Bar | 0 |
| dst_file = _ | not allowed |

### SM120Latency::war

| Case | Value |
|---|---|
| dst_file = GPR | let write_latency = op_reg_latency(write, false, dst_idx); let read_latency = op_reg_latency(read, true, src_idx); war(read_latency, write_latency, false) + max( latency_adjust(read_latency), latency_adjust(write_latency), ) |
| dst_file = UGPR | let write_latency = op_ureg_latency(write, false, dst_idx); let read_latency = op_ureg_latency(read, true, src_idx); war(read_latency, write_latency, false) |
| dst_file = Pred | let write_latency = op_pred_latency(write); let read_latency = op_pred_latency(read); war(read_latency, write_latency, false) |
| dst_file = UPred | let write_latency = op_upred_latency(write); let read_latency = op_upred_latency(read); war(read_latency, write_latency, false) |
| dst_file = _ | not allowed |

### SM120Latency::waw

| Case | Value |
|---|---|
| dst_file = GPR | let write1_latency = op_reg_latency(a, false, a_dst_idx); let write2_latency = op_reg_latency(b, false, b_dst_idx); waw(write1_latency, write2_latency, a_op_pred) + max( latency_adjust(write1_latency), latency_adjust(write2_latency), ) |
| dst_file = UGPR | let write1_latency = op_ureg_latency(a, false, a_dst_idx); let write2_latency = op_ureg_latency(b, false, b_dst_idx); waw(write1_latency, write2_latency, a_op_pred) |
| dst_file = Pred | let write1_latency = op_pred_latency(a); let write2_latency = op_pred_latency(b); waw(write1_latency, write2_latency, a_op_pred) |
| dst_file = UPred | let write1_latency = op_upred_latency(a); let write2_latency = op_upred_latency(b); waw(write1_latency, write2_latency, false) |
| dst_file = _ | not allowed |

## Blackwell latency matrices (SM 10.0 tables, used for SM 12.x with adjustment)

Each table's first header cell names the hazard. Rows are the category of the second instruction of the pair (the reader for RAW, the
writer for WAR, the later writer for WAW); columns are the category of the first instruction (the writer for RAW, the reader for WAR,
the earlier writer for WAW). A number is the minimum distance in cycles between the two instructions; "N, sb" means the first
instruction is variable-latency and must signal a scoreboard that the second waits on (N is the extra issue distance); "A+B" means B
cycles, or A+B cycles when the first instruction carries a guard predicate; "none" means the pair cannot occur.

### pred_raw

| raw | disp alu | disp dual alu | coupled | dualalu | r2p | r2ur | fma | fp16 | hfma2 mma | redirected fp64 | decoupled | guard |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| disp_alu | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 14 | 14 | 1, sb | none |
| disp_dual_alu | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 14 | 14 | 1, sb | none |
| coupled | 4 | 4 | 4 | 4 | 5 | 8 | 5 | 5 | 6 | 6 | 1, sb | none |
| dualalu | 4 | 4 | 4 | 4 | 5 | 8 | 5 | 5 | 6 | 6 | 1, sb | none |
| r2p | 4 | 4 | 4 | 4 | 5 | 8 | 5 | 5 | 6 | 6 | 1, sb | none |
| r2ur | none | none | none | none | none | none | none | none | none | none | none | none |
| fma | 5 | 5 | 5 | 5 | 5 | 13 | 4 | 5 | 6 | 6 | 1, sb | none |
| fp16 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 5 | 14 | 14 | 1, sb | none |
| hfma2_mma | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 6 | 6 | 1, sb | none |
| redirected_fp64 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 6 | 6 | 1, sb | none |
| decoupled | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 14 | 14 | 1, sb | none |
| guard | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 14 | 14 | 1, sb | none |

### pred_war

| war | disp alu | disp dual alu | coupled | dualalu | r2p | r2ur | fma | fp16 | hfma2 mma | redirected fp64 | decoupled | guard |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| disp_alu | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| disp_dual_alu | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| coupled | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| dualalu | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| r2p | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| r2ur | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| fma | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| fp16 | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| hfma2_mma | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| redirected_fp64 | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| decoupled | 1 | 1 | 1 | 1 | 1 | none | 1 | 1 | 1 | 1 | 1 | 1 |
| guard | none | none | none | none | none | none | none | none | none | none | none | none |

### pred_waw

| waw | disp alu | disp dual alu | coupled | dualalu | r2p | r2ur | fma | fp16 | hfma2 mma | redirected fp64 | decoupled | guard |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| disp_alu | 1 | 1 | 1 | 1 | 1 | 1+7 | 1 | 1 | 2 | 2 | 1, sb | none |
| disp_dual_alu | 1 | 1 | 1 | 1 | 1 | 1+7 | 1 | 1 | 2 | 2 | 1, sb | none |
| coupled | 1 | 1 | 1 | 1 | 1 | 1+7 | 1 | 1 | 2 | 2 | 1, sb | none |
| dualalu | 1 | 1 | 1 | 1 | 1 | 1+7 | 1 | 1 | 2 | 2 | 1, sb | none |
| r2p | 1 | 1 | 1 | 1 | 1 | 1+7 | 1 | 1 | 2 | 2 | 1, sb | none |
| r2ur | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 2 | 2 | 1, sb | none |
| fma | 1 | 1 | 1 | 1 | 1 | 1+8 | 1 | 1 | 2 | 2 | 1, sb | none |
| fp16 | 2+6 | 2+6 | 2+6 | 2+6 | 2+6 | 2+6 | 2+6 | 1 | 2+7 | 2+7 | 1, sb | none |
| hfma2_mma | 2+5 | 2+5 | 2+5 | 2+5 | 2+5 | 2+5 | 2+5 | 2+5 | 1 | 1 | 1, sb | none |
| redirected_fp64 | 2+5 | 2+5 | 2+5 | 2+5 | 2+5 | 2+5 | 2+5 | 2+5 | 1 | 1 | 1, sb | none |
| decoupled | 2+10 | 2+10 | 2+10 | 2+10 | 2+10 | 2+10 | 2+10 | 2+10 | 1+12 | 1+12 | 1, sb | none |
| guard | none | none | none | none | none | none | none | none | none | none | none | none |

### reg_raw

| raw | alu | dualalu | disp 64 | fma | fma alu | imad wide read ab | imad wide read cl | imad wide read ch | imad wide write dl | imad wide write dh | fp16 | fp16 alu | fp16 f32 | hfma2 mma | redirected fp64 | imma | hmma | dmma | branch | decoupled | decoupled agu |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| alu | 4 | 4 | 6 | 5 | 5 | none | none | none | 3 | 5 | 5 | 5 | 5 | 10 | 10 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| dualalu | 4 | 4 | 6 | 5 | 5 | none | none | none | 3 | 5 | 5 | 5 | 5 | 10 | 10 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| disp_64 | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| fma | 5 | 5 | 6 | 4 | 4 | none | none | none | 2 | 4 | 5 | 5 | 5 | 10 | 10 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| fma_alu | 5 | 5 | 6 | 4 | 4 | none | none | none | 2 | 4 | 5 | 5 | 5 | 10 | 10 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| imad_wide_read_ab | 5 | 5 | 6 | 4 | 4 | none | none | none | 4 | 6 | 5 | 5 | 5 | 10 | 10 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| imad_wide_read_cl | 5 | 5 | 6 | 4 | 4 | none | none | none | 2 | 4 | 5 | 5 | 5 | 10 | 10 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| imad_wide_read_ch | 3 | 3 | 4 | 2 | 2 | none | none | none | 2 | 2 | 3 | 3 | 3 | 8 | 8 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| imad_wide_write_dl | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| imad_wide_write_dh | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| fp16 | 5 | 5 | 6 | 5 | 5 | none | none | none | 3 | 5 | 4 | 5 | 5 | 10 | 10 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| fp16_alu | 5 | 5 | 6 | 5 | 5 | none | none | none | 3 | 5 | 5 | 4 | 5 | 10 | 10 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| fp16_f32 | 5 | 5 | 6 | 5 | 5 | none | none | none | 3 | 5 | 5 | 5 | 5 | 10 | 10 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| hfma2_mma | 6 | 6 | 6 | 6 | 6 | none | none | none | 6 | 6 | 6 | 6 | 6 | 8 | 10 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| redirected_fp64 | 6 | 6 | 6 | 6 | 6 | none | none | none | 6 | 6 | 6 | 6 | 6 | 8 | 8 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| imma | 7 | 7 | 7 | 7 | 7 | none | none | none | 7 | 7 | 7 | 7 | 7 | 11 | 11 | 20 | 20 | 1, sb | 1, sb | 1, sb | 1, sb |
| hmma | 7 | 7 | 7 | 7 | 7 | none | none | none | 7 | 7 | 7 | 7 | 7 | 11 | 11 | 20 | 20 | 1, sb | 1, sb | 1, sb | 1, sb |
| dmma | 7 | 7 | 7 | 7 | 7 | none | none | none | 7 | 7 | 7 | 7 | 7 | 11 | 11 | 20 | 20 | 1, sb | 1, sb | 1, sb | 1, sb |
| branch | 4 | 4 | 4 | 4 | 4 | none | none | none | 4 | 4 | 4 | 4 | 4 | 6 | 6 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| decoupled | 4 | 4 | 4 | 4 | 4 | none | none | none | 4 | 4 | 4 | 4 | 4 | 6 | 6 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |
| decoupled_agu | 5 | 5 | 5 | 5 | 5 | none | none | none | 5 | 5 | 5 | 5 | 5 | 7 | 7 | 19 | 19 | 1, sb | 1, sb | 1, sb | 1, sb |

### reg_war

| war | alu | dualalu | disp 64 | fma | fma alu | imad wide read ab | imad wide read cl | imad wide read ch | imad wide write dl | imad wide write dh | fp16 | fp16 alu | fp16 f32 | hfma2 mma | redirected fp64 | imma | hmma | dmma | branch | decoupled | decoupled agu |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| alu | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| dualalu | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| disp_64 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| fma | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| fma_alu | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| imad_wide_read_ab | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| imad_wide_read_cl | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| imad_wide_read_ch | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| imad_wide_write_dl | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| imad_wide_write_dh | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| fp16 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| fp16_alu | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| fp16_f32 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| hfma2_mma | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| redirected_fp64 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| imma | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | none | none | 2 | 2 | 2 | 2 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| hmma | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | none | none | 2 | 2 | 2 | 2 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| dmma | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | none | none | 2 | 2 | 2 | 2 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| branch | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | none | none | 2 | 2 | 2 | 2 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| decoupled | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | none | none | 2 | 2 | 2 | 2 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| decoupled_agu | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | none | none | 2 | 2 | 2 | 2 | 1 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |

### reg_waw

| waw | alu | dualalu | disp 64 | fma | fma alu | imad wide read ab | imad wide read cl | imad wide read ch | imad wide write dl | imad wide write dh | fp16 | fp16 alu | fp16 f32 | hfma2 mma | redirected fp64 | imma | hmma | dmma | branch | decoupled | decoupled agu |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| alu | 1 | 1 | 1+1 | 1 | 1 | none | none | none | 1 | 1 | 1 | 1 | 1 | 3+3 | 3+3 | 14+2 | 14+2 | 1, sb | 1, sb | 1, sb | 1, sb |
| dualalu | 1 | 1 | 1+1 | 1 | 1 | none | none | none | 1 | 1 | 1 | 1 | 1 | 3+3 | 3+3 | 14+2 | 14+2 | 1, sb | 1, sb | 1, sb | 1, sb |
| disp_64 | 1 | 1 | 1 | 1 | 1 | none | none | none | 1 | 1 | 1 | 1 | 1 | 3+1 | 3+1 | 14+1 | 14+1 | 1, sb | 1, sb | 1, sb | 1, sb |
| fma | 1 | 1 | 1+1 | 1 | 1 | none | none | none | 1 | 1+1 | 1 | 1 | 1 | 3+3 | 3+3 | 14+3 | 14+3 | 1, sb | 1, sb | 1, sb | 1, sb |
| fma_alu | 1 | 1 | 1+1 | 1 | 1 | none | none | none | 1 | 1+1 | 1 | 1 | 1 | 3+3 | 3+3 | 14+3 | 14+3 | 1, sb | 1, sb | 1, sb | 1, sb |
| imad_wide_read_ab | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| imad_wide_read_cl | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| imad_wide_read_ch | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| imad_wide_write_dl | 1+2 | 1+2 | 1+3 | 1+1 | 1+1 | none | none | none | 1 | 1+1 | 1+2 | 1+2 | 1+2 | 5+3 | 5+3 | 14+3 | 14+3 | 1, sb | 1, sb | 1, sb | 1, sb |
| imad_wide_write_dh | 1 | 1 | 1+1 | 1 | 1 | none | none | none | 1 | 1 | 1 | 1 | 1 | 5+1 | 5+1 | 14+3 | 14+3 | 1, sb | 1, sb | 1, sb | 1, sb |
| fp16 | 1 | 1 | 1+1 | 1 | 1 | none | none | none | 1 | 1 | 1 | 1 | 1 | 3+3 | 3+3 | 14+2 | 14+2 | 1, sb | 1, sb | 1, sb | 1, sb |
| fp16_alu | 1 | 1 | 1+1 | 1 | 1 | none | none | none | 1 | 1 | 1 | 1 | 1 | 3+3 | 3+3 | 14+2 | 14+2 | 1, sb | 1, sb | 1, sb | 1, sb |
| fp16_f32 | 1 | 1 | 1 | 1 | 1 | none | none | none | 1 | 1 | 1 | 1 | 1 | 3+2 | 3+2 | 14+2 | 14+2 | 1, sb | 1, sb | 1, sb | 1, sb |
| hfma2_mma | 1 | 1 | 1 | 1 | 1 | none | none | none | 1 | 1 | 1 | 1 | 1 | 1 | 3 | 14 | 14 | 1, sb | 1, sb | 1, sb | 1, sb |
| redirected_fp64 | 1 | 1 | 1 | 1 | 1 | none | none | none | 1 | 1 | 1 | 1 | 1 | 2 | 1 | 13 | 13 | 1, sb | 1, sb | 1, sb | 1, sb |
| imma | 2 | 2 | 2 | 2 | 2 | none | none | none | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| hmma | 2 | 2 | 2 | 2 | 2 | none | none | none | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 1 | 1 | 1, sb | 1, sb | 1, sb | 1, sb |
| dmma | 2+4 | 2+4 | 2+4 | 2+4 | 2+4 | none | none | none | 2+4 | 2+4 | 2+4 | 2+4 | 2+4 | 2+8 | 2+8 | 10+9 | 10+9 | 1, sb | 1, sb | 1, sb | 1, sb |
| branch | 1+5 | 1+5 | 1+5 | 1+5 | 1+5 | none | none | none | 1+5 | 1+5 | 1+5 | 1+5 | 1+5 | 1+9 | 1+9 | 13+6 | 13+6 | 1, sb | 1, sb | 1, sb | 1, sb |
| decoupled | 1+5 | 1+5 | 1+5 | 1+5 | 1+5 | none | none | none | 1+5 | 1+5 | 1+5 | 1+5 | 1+5 | 1+9 | 1+9 | 13+6 | 13+6 | 1, sb | 1, sb | 1, sb | 1, sb |
| decoupled_agu | 1+5 | 1+5 | 1+5 | 1+5 | 1+5 | none | none | none | 1+5 | 1+5 | 1+5 | 1+5 | 1+5 | 1+9 | 1+9 | 13+6 | 13+6 | 1, sb | 1, sb | 1, sb | 1, sb |

### upred_raw

| raw | coupled | udp | voteu | u guard | bra jmp | uldc mma | usetmaxreg |
|---|---|---|---|---|---|---|---|
| coupled | none | 6 | 1 | none | none | none | 1, sb |
| udp | none | 4 | 1 | none | none | none | 1, sb |
| voteu | none | none | none | none | none | none | none |
| u_guard | none | 11 | 5 | none | none | none | 1, sb |
| bra_jmp | none | 9 | 2 | none | none | none | 1, sb |
| uldc_mma | none | 11 | 5 | none | none | none | 1, sb |
| usetmaxreg | none | none | none | none | none | none | none |

### upred_war

| war | coupled | udp | voteu | u guard | bra jmp | uldc mma | usetmaxreg |
|---|---|---|---|---|---|---|---|
| coupled | none | none | none | none | none | none | none |
| udp | 1 | 1 | none | 1 | 1 | 1 | none |
| voteu | 2 | 2 | none | 1 | 1 | 1 | none |
| u_guard | none | none | none | none | none | none | none |
| bra_jmp | none | none | none | none | none | none | none |
| uldc_mma | none | none | none | none | none | none | none |
| usetmaxreg | 1 | 1 | none | 1 | 1 | 1 | none |

### upred_waw

| waw | coupled | udp | voteu | u guard | bra jmp | uldc mma | usetmaxreg |
|---|---|---|---|---|---|---|---|
| coupled | none | none | none | none | none | none | none |
| udp | none | 1 | 1 | none | none | none | 1, sb |
| voteu | none | 7 | 1 | none | none | none | 1, sb |
| u_guard | none | none | none | none | none | none | none |
| bra_jmp | none | none | none | none | none | none | none |
| uldc_mma | none | none | none | none | none | none | none |
| usetmaxreg | none | 8+2 | 8 | none | none | none | 1, sb |

### ureg_raw

| raw | coupled | coupled mma | decoupled | branch | coupled bindless | decoupled bindless | hfma2 mma | to ur | tex | tma | rpcmov 64 | udp | uldc | umov | elect | r2ur | voteu |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| coupled | none | none | none | none | none | none | none | 1, sb | none | none | none | 6 | 2 | 2 | 2 | 13 | 2 |
| coupled_mma | none | none | none | none | none | none | none | 1, sb | none | none | none | 6 | 2 | 2 | 2 | 13 | 2 |
| decoupled | none | none | none | none | none | none | none | 1, sb | none | none | none | 9 | 2 | 2 | 2 | 13 | 2 |
| branch | none | none | none | none | none | none | none | 1, sb | none | none | none | 10 | 3 | 3 | 3 | 13 | 3 |
| coupled_bindless | none | none | none | none | none | none | none | 1, sb | none | none | none | 12 | 5 | 5 | 5 | 15 | 5 |
| decoupled_bindless | none | none | none | none | none | none | none | 1, sb | none | none | none | 12 | 5 | 5 | 5 | 15 | 5 |
| hfma2_mma | none | none | none | none | none | none | none | 1, sb | none | none | none | 9 | 2 | 2 | 2 | 13 | 2 |
| to_ur | none | none | none | none | none | none | none | 1, sb | none | none | none | 12 | 5 | 5 | 5 | 13 | 5 |
| tex | none | none | none | none | none | none | none | 1, sb | none | none | none | 9 | 2 | 2 | 2 | 13 | 2 |
| tma | none | none | none | none | none | none | none | 1, sb | none | none | none | 9 | 2 | 2 | 2 | 13 | 2 |
| rpcmov_64 | none | none | none | none | none | none | none | 1, sb | none | none | none | 9 | 2 | 2 | 2 | 13 | 2 |
| udp | none | none | none | none | none | none | none | 1, sb | none | none | none | 4 | 2 | 2 | 2 | 13 | 2 |
| uldc | none | none | none | none | none | none | none | 1, sb | none | none | none | 12 | 5 | 5 | 5 | 15 | 5 |
| umov | none | none | none | none | none | none | none | 1, sb | none | none | none | 7 | 2 | 2 | 2 | 13 | 2 |
| elect | none | none | none | none | none | none | none | 1, sb | none | none | none | 8 | 2 | 2 | 2 | 13 | 2 |
| r2ur | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| voteu | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |

### ureg_war

| war | coupled | coupled mma | decoupled | branch | coupled bindless | decoupled bindless | hfma2 mma | to ur | tex | tma | rpcmov 64 | udp | uldc | umov | elect | r2ur | voteu |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| coupled | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| coupled_mma | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| decoupled | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| branch | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| coupled_bindless | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| decoupled_bindless | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| hfma2_mma | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| to_ur | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1 | 1, sb | 1 | 1 | 1 | 1 | 1 | none | none |
| tex | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| tma | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| rpcmov_64 | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| udp | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1 | 1, sb | 1 | 1 | 1 | 1 | 1 | none | none |
| uldc | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1 | 1, sb | 1 | 3 | 1 | 1 | 1 | none | none |
| umov | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1 | 1, sb | 1 | 3 | 1 | 1 | 1 | none | none |
| elect | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1 | 1, sb | 1 | 3 | 1 | 1 | 1 | none | none |
| r2ur | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1 | 1, sb | 1 | 1 | 1 | 1 | 1 | none | none |
| voteu | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1, sb | 1 | 1, sb | 1 | 3 | 1 | 1 | 1 | none | none |

### ureg_waw

| waw | coupled | coupled mma | decoupled | branch | coupled bindless | decoupled bindless | hfma2 mma | to ur | tex | tma | rpcmov 64 | udp | uldc | umov | elect | r2ur | voteu |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| coupled | none | none | none | none | none | none | none | 1, sb | none | none | none | none | none | none | none | none | none |
| coupled_mma | none | none | none | none | none | none | none | 1, sb | none | none | none | none | none | none | none | none | none |
| decoupled | none | none | none | none | none | none | none | 1, sb | none | none | none | none | none | none | none | none | none |
| branch | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| coupled_bindless | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| decoupled_bindless | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| hfma2_mma | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| to_ur | none | none | none | none | none | none | none | 1, sb | none | none | none | 4+7 | 4 | 4 | 4 | 4+10 | 4 |
| tex | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| tma | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| rpcmov_64 | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none | none |
| udp | none | none | none | none | none | none | none | 1, sb | none | none | none | 1 | 1 | 1 | 1 | 4+5 | 1 |
| uldc | none | none | none | none | none | none | none | 1, sb | none | none | none | 7 | 1 | 1 | 1 | 10+1 | 1 |
| umov | none | none | none | none | none | none | none | 1, sb | none | none | none | 7 | 1 | 1 | 1 | 10+1 | 1 |
| elect | none | none | none | none | none | none | none | 1, sb | none | none | none | 7 | 1 | 1 | 1 | 10+1 | 1 |
| r2ur | none | none | none | none | none | none | none | 1, sb | none | none | none | 7 | 1 | 1 | 1 | 1 | 1 |
| voteu | none | none | none | none | none | none | none | 1, sb | none | none | none | 7 | 1 | 1 | 1 | 10+1 | 1 |
