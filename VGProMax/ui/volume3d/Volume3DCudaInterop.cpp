#include "Volume3DCudaInterop.h"

#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
#include <windows.h>
#include <cuda.h>

#include <QDebug>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <malloc.h>
#include <string>
#include <vector>

namespace vg::volume3d::cuda {
namespace {

constexpr std::uint64_t kFdkWorkspaceReserveBytes = 512ull * 1024ull * 1024ull;
// Leave generous free physical RAM for Windows, Qt, projections, and CUDA/cuFFT
// internal host allocations; pinning nearly all RAM poisons the WDDM CUDA context.
constexpr std::uint64_t kHostPinSafetyReserveBytes = 2048ull * 1024ull * 1024ull;
constexpr std::size_t kHostAllocationAlignment = 4096;

// Generated from 64-bit trilinear downsample kernels (downsample_f32, downsample_u16)
// targeting sm_75 with PTX ISA 6.5 for wide NVIDIA driver compatibility.
constexpr const char kDownsamplePtx[] = R"PTX(
.version 6.5
.target sm_75
.address_size 64

.visible .entry downsample_f32(
	.param .u64 downsample_f32_param_0,
	.param .u64 downsample_f32_param_1,
	.param .u32 downsample_f32_param_2,
	.param .u32 downsample_f32_param_3,
	.param .u32 downsample_f32_param_4,
	.param .u32 downsample_f32_param_5,
	.param .u32 downsample_f32_param_6,
	.param .u32 downsample_f32_param_7
)
{
	.reg .pred 	%p<7>;
	.reg .f32 	%f<64>;
	.reg .b32 	%r<34>;
	.reg .b64 	%rd<67>;

	ld.param.u64 	%rd11, [downsample_f32_param_0];
	ld.param.u64 	%rd12, [downsample_f32_param_1];
	ld.param.u32 	%r1, [downsample_f32_param_2];
	ld.param.u32 	%r2, [downsample_f32_param_3];
	ld.param.u32 	%r3, [downsample_f32_param_4];
	ld.param.u32 	%r4, [downsample_f32_param_5];
	ld.param.u32 	%r5, [downsample_f32_param_6];
	ld.param.u32 	%r6, [downsample_f32_param_7];
	cvt.u64.u32 	%rd1, %r4;
	mul.wide.u32 	%rd2, %r5, %r4;
	cvt.u64.u32 	%rd13, %r6;
	mul.lo.s64 	%rd14, %rd2, %rd13;
	mov.u32 	%r7, %ctaid.x;
	mov.u32 	%r8, %ntid.x;
	mul.wide.u32 	%rd15, %r7, %r8;
	mov.u32 	%r9, %tid.x;
	cvt.u64.u32 	%rd16, %r9;
	add.s64 	%rd3, %rd15, %rd16;
	setp.ge.u64 	%p1, %rd3, %rd14;
	@%p1 bra 	$L__BB0_8;

	or.b64  	%rd17, %rd3, %rd2;
	and.b64  	%rd18, %rd17, -4294967296;
	setp.eq.s64 	%p2, %rd18, 0;
	@%p2 bra 	$L__BB0_3;

	div.u64 	%rd65, %rd3, %rd2;
	bra.uni 	$L__BB0_4;

$L__BB0_3:
	cvt.u32.u64 	%r10, %rd2;
	cvt.u32.u64 	%r11, %rd3;
	div.u32 	%r12, %r11, %r10;
	cvt.u64.u32 	%rd65, %r12;

$L__BB0_4:
	and.b64  	%rd19, %rd65, 4294967295;
	mul.lo.s64 	%rd20, %rd19, %rd2;
	sub.s64 	%rd7, %rd3, %rd20;
	and.b64  	%rd21, %rd7, -4294967296;
	setp.eq.s64 	%p3, %rd21, 0;
	@%p3 bra 	$L__BB0_6;

	div.u64 	%rd66, %rd7, %rd1;
	bra.uni 	$L__BB0_7;

$L__BB0_6:
	cvt.u32.u64 	%r13, %rd1;
	cvt.u32.u64 	%r14, %rd7;
	div.u32 	%r15, %r14, %r13;
	cvt.u64.u32 	%rd66, %r15;

$L__BB0_7:
	cvta.to.global.u64 	%rd22, %rd11;
	mul.lo.s64 	%rd23, %rd66, %rd1;
	sub.s64 	%rd24, %rd7, %rd23;
	cvt.u32.u64 	%r16, %rd24;
	cvt.rn.f32.u32 	%f1, %r16;
	add.f32 	%f2, %f1, 0f3F000000;
	cvt.rn.f32.u32 	%f3, %r4;
	cvt.rn.f32.u32 	%f4, %r1;
	div.rn.f32 	%f5, %f4, %f3;
	fma.rn.f32 	%f6, %f5, %f2, 0fBF000000;
	cvt.u32.u64 	%r17, %rd66;
	cvt.rn.f32.u32 	%f7, %r17;
	add.f32 	%f8, %f7, 0f3F000000;
	cvt.rn.f32.u32 	%f9, %r5;
	cvt.rn.f32.u32 	%f10, %r2;
	div.rn.f32 	%f11, %f10, %f9;
	fma.rn.f32 	%f12, %f11, %f8, 0fBF000000;
	cvt.u32.u64 	%r18, %rd65;
	cvt.rn.f32.u32 	%f13, %r18;
	add.f32 	%f14, %f13, 0f3F000000;
	cvt.rn.f32.u32 	%f15, %r6;
	cvt.rn.f32.u32 	%f16, %r3;
	div.rn.f32 	%f17, %f16, %f15;
	fma.rn.f32 	%f18, %f17, %f14, 0fBF000000;
	mov.f32 	%f19, 0f00000000;
	max.f32 	%f20, %f6, %f19;
	add.s32 	%r19, %r1, -1;
	cvt.rn.f32.u32 	%f21, %r19;
	min.f32 	%f22, %f20, %f21;
	max.f32 	%f23, %f12, %f19;
	add.s32 	%r20, %r2, -1;
	cvt.rn.f32.u32 	%f24, %r20;
	min.f32 	%f25, %f23, %f24;
	max.f32 	%f26, %f18, %f19;
	add.s32 	%r21, %r3, -1;
	cvt.rn.f32.u32 	%f27, %r21;
	min.f32 	%f28, %f26, %f27;
	cvt.rmi.f32.f32 	%f29, %f22;
	cvt.rzi.u32.f32 	%r22, %f29;
	cvt.rmi.f32.f32 	%f30, %f25;
	cvt.rzi.u32.f32 	%r23, %f30;
	cvt.rmi.f32.f32 	%f31, %f28;
	cvt.rzi.u32.f32 	%r24, %f31;
	add.s32 	%r25, %r22, 1;
	setp.lt.u32 	%p4, %r25, %r1;
	selp.u32 	%r26, 1, 0, %p4;
	add.s32 	%r27, %r22, %r26;
	add.s32 	%r28, %r23, 1;
	setp.lt.u32 	%p5, %r28, %r2;
	selp.u32 	%r29, 1, 0, %p5;
	add.s32 	%r30, %r23, %r29;
	add.s32 	%r31, %r24, 1;
	setp.lt.u32 	%p6, %r31, %r3;
	selp.u32 	%r32, 1, 0, %p6;
	add.s32 	%r33, %r24, %r32;
	cvt.rn.f32.u32 	%f32, %r22;
	sub.f32 	%f33, %f22, %f32;
	cvt.rn.f32.u32 	%f34, %r23;
	sub.f32 	%f35, %f25, %f34;
	cvt.rn.f32.u32 	%f36, %r24;
	sub.f32 	%f37, %f28, %f36;
	mul.wide.u32 	%rd25, %r2, %r1;
	cvt.u64.u32 	%rd26, %r24;
	mul.lo.s64 	%rd27, %rd25, %rd26;
	mul.wide.u32 	%rd28, %r23, %r1;
	add.s64 	%rd29, %rd27, %rd28;
	mul.wide.u32 	%rd30, %r30, %r1;
	add.s64 	%rd31, %rd30, %rd27;
	cvt.u64.u32 	%rd32, %r33;
	mul.lo.s64 	%rd33, %rd25, %rd32;
	add.s64 	%rd34, %rd33, %rd28;
	add.s64 	%rd35, %rd33, %rd30;
	cvt.u64.u32 	%rd36, %r22;
	add.s64 	%rd37, %rd29, %rd36;
	shl.b64 	%rd38, %rd37, 2;
	add.s64 	%rd39, %rd22, %rd38;
	cvt.u64.u32 	%rd40, %r27;
	add.s64 	%rd41, %rd29, %rd40;
	shl.b64 	%rd42, %rd41, 2;
	add.s64 	%rd43, %rd22, %rd42;
	add.s64 	%rd44, %rd31, %rd36;
	shl.b64 	%rd45, %rd44, 2;
	add.s64 	%rd46, %rd22, %rd45;
	add.s64 	%rd47, %rd31, %rd40;
	shl.b64 	%rd48, %rd47, 2;
	add.s64 	%rd49, %rd22, %rd48;
	add.s64 	%rd50, %rd34, %rd36;
	shl.b64 	%rd51, %rd50, 2;
	add.s64 	%rd52, %rd22, %rd51;
	add.s64 	%rd53, %rd34, %rd40;
	shl.b64 	%rd54, %rd53, 2;
	add.s64 	%rd55, %rd22, %rd54;
	add.s64 	%rd56, %rd35, %rd36;
	shl.b64 	%rd57, %rd56, 2;
	add.s64 	%rd58, %rd22, %rd57;
	add.s64 	%rd59, %rd35, %rd40;
	shl.b64 	%rd60, %rd59, 2;
	add.s64 	%rd61, %rd22, %rd60;
	mov.f32 	%f38, 0f3F800000;
	sub.f32 	%f39, %f38, %f33;
	ld.global.nc.f32 	%f40, [%rd39];
	ld.global.nc.f32 	%f41, [%rd43];
	mul.f32 	%f42, %f33, %f41;
	fma.rn.f32 	%f43, %f39, %f40, %f42;
	ld.global.nc.f32 	%f44, [%rd46];
	ld.global.nc.f32 	%f45, [%rd49];
	mul.f32 	%f46, %f33, %f45;
	fma.rn.f32 	%f47, %f39, %f44, %f46;
	ld.global.nc.f32 	%f48, [%rd52];
	ld.global.nc.f32 	%f49, [%rd55];
	mul.f32 	%f50, %f33, %f49;
	fma.rn.f32 	%f51, %f39, %f48, %f50;
	ld.global.nc.f32 	%f52, [%rd58];
	ld.global.nc.f32 	%f53, [%rd61];
	mul.f32 	%f54, %f33, %f53;
	fma.rn.f32 	%f55, %f39, %f52, %f54;
	sub.f32 	%f56, %f38, %f35;
	mul.f32 	%f57, %f35, %f47;
	fma.rn.f32 	%f58, %f56, %f43, %f57;
	mul.f32 	%f59, %f35, %f55;
	fma.rn.f32 	%f60, %f56, %f51, %f59;
	sub.f32 	%f61, %f38, %f37;
	mul.f32 	%f62, %f37, %f60;
	fma.rn.f32 	%f63, %f61, %f58, %f62;
	cvta.to.global.u64 	%rd62, %rd12;
	shl.b64 	%rd63, %rd3, 2;
	add.s64 	%rd64, %rd62, %rd63;
	st.global.f32 	[%rd64], %f63;

$L__BB0_8:
	ret;
}

.visible .entry downsample_u16(
	.param .u64 downsample_u16_param_0,
	.param .u64 downsample_u16_param_1,
	.param .u32 downsample_u16_param_2,
	.param .u32 downsample_u16_param_3,
	.param .u32 downsample_u16_param_4,
	.param .u32 downsample_u16_param_5,
	.param .u32 downsample_u16_param_6,
	.param .u32 downsample_u16_param_7
)
{
	.reg .pred 	%p<7>;
	.reg .b16 	%rs<9>;
	.reg .f32 	%f<69>;
	.reg .b32 	%r<35>;
	.reg .b64 	%rd<67>;

	ld.param.u64 	%rd11, [downsample_u16_param_0];
	ld.param.u64 	%rd12, [downsample_u16_param_1];
	ld.param.u32 	%r1, [downsample_u16_param_2];
	ld.param.u32 	%r2, [downsample_u16_param_3];
	ld.param.u32 	%r3, [downsample_u16_param_4];
	ld.param.u32 	%r4, [downsample_u16_param_5];
	ld.param.u32 	%r5, [downsample_u16_param_6];
	ld.param.u32 	%r6, [downsample_u16_param_7];
	cvt.u64.u32 	%rd1, %r4;
	mul.wide.u32 	%rd2, %r5, %r4;
	cvt.u64.u32 	%rd13, %r6;
	mul.lo.s64 	%rd14, %rd2, %rd13;
	mov.u32 	%r7, %ctaid.x;
	mov.u32 	%r8, %ntid.x;
	mul.wide.u32 	%rd15, %r7, %r8;
	mov.u32 	%r9, %tid.x;
	cvt.u64.u32 	%rd16, %r9;
	add.s64 	%rd3, %rd15, %rd16;
	setp.ge.u64 	%p1, %rd3, %rd14;
	@%p1 bra 	$L__BB1_8;

	or.b64  	%rd17, %rd3, %rd2;
	and.b64  	%rd18, %rd17, -4294967296;
	setp.eq.s64 	%p2, %rd18, 0;
	@%p2 bra 	$L__BB1_3;

	div.u64 	%rd65, %rd3, %rd2;
	bra.uni 	$L__BB1_4;

$L__BB1_3:
	cvt.u32.u64 	%r10, %rd2;
	cvt.u32.u64 	%r11, %rd3;
	div.u32 	%r12, %r11, %r10;
	cvt.u64.u32 	%rd65, %r12;

$L__BB1_4:
	and.b64  	%rd19, %rd65, 4294967295;
	mul.lo.s64 	%rd20, %rd19, %rd2;
	sub.s64 	%rd7, %rd3, %rd20;
	and.b64  	%rd21, %rd7, -4294967296;
	setp.eq.s64 	%p3, %rd21, 0;
	@%p3 bra 	$L__BB1_6;

	div.u64 	%rd66, %rd7, %rd1;
	bra.uni 	$L__BB1_7;

$L__BB1_6:
	cvt.u32.u64 	%r13, %rd1;
	cvt.u32.u64 	%r14, %rd7;
	div.u32 	%r15, %r14, %r13;
	cvt.u64.u32 	%rd66, %r15;

$L__BB1_7:
	cvta.to.global.u64 	%rd22, %rd11;
	mul.lo.s64 	%rd23, %rd66, %rd1;
	sub.s64 	%rd24, %rd7, %rd23;
	cvt.u32.u64 	%r16, %rd24;
	cvt.rn.f32.u32 	%f1, %r16;
	add.f32 	%f2, %f1, 0f3F000000;
	cvt.rn.f32.u32 	%f3, %r4;
	cvt.rn.f32.u32 	%f4, %r1;
	div.rn.f32 	%f5, %f4, %f3;
	fma.rn.f32 	%f6, %f5, %f2, 0fBF000000;
	cvt.u32.u64 	%r17, %rd66;
	cvt.rn.f32.u32 	%f7, %r17;
	add.f32 	%f8, %f7, 0f3F000000;
	cvt.rn.f32.u32 	%f9, %r5;
	cvt.rn.f32.u32 	%f10, %r2;
	div.rn.f32 	%f11, %f10, %f9;
	fma.rn.f32 	%f12, %f11, %f8, 0fBF000000;
	cvt.u32.u64 	%r18, %rd65;
	cvt.rn.f32.u32 	%f13, %r18;
	add.f32 	%f14, %f13, 0f3F000000;
	cvt.rn.f32.u32 	%f15, %r6;
	cvt.rn.f32.u32 	%f16, %r3;
	div.rn.f32 	%f17, %f16, %f15;
	fma.rn.f32 	%f18, %f17, %f14, 0fBF000000;
	mov.f32 	%f19, 0f00000000;
	max.f32 	%f20, %f6, %f19;
	add.s32 	%r19, %r1, -1;
	cvt.rn.f32.u32 	%f21, %r19;
	min.f32 	%f22, %f20, %f21;
	max.f32 	%f23, %f12, %f19;
	add.s32 	%r20, %r2, -1;
	cvt.rn.f32.u32 	%f24, %r20;
	min.f32 	%f25, %f23, %f24;
	max.f32 	%f26, %f18, %f19;
	add.s32 	%r21, %r3, -1;
	cvt.rn.f32.u32 	%f27, %r21;
	min.f32 	%f28, %f26, %f27;
	cvt.rmi.f32.f32 	%f29, %f22;
	cvt.rzi.u32.f32 	%r22, %f29;
	cvt.rmi.f32.f32 	%f30, %f25;
	cvt.rzi.u32.f32 	%r23, %f30;
	cvt.rmi.f32.f32 	%f31, %f28;
	cvt.rzi.u32.f32 	%r24, %f31;
	add.s32 	%r25, %r22, 1;
	setp.lt.u32 	%p4, %r25, %r1;
	selp.u32 	%r26, 1, 0, %p4;
	add.s32 	%r27, %r22, %r26;
	add.s32 	%r28, %r23, 1;
	setp.lt.u32 	%p5, %r28, %r2;
	selp.u32 	%r29, 1, 0, %p5;
	add.s32 	%r30, %r23, %r29;
	add.s32 	%r31, %r24, 1;
	setp.lt.u32 	%p6, %r31, %r3;
	selp.u32 	%r32, 1, 0, %p6;
	add.s32 	%r33, %r24, %r32;
	cvt.rn.f32.u32 	%f32, %r22;
	sub.f32 	%f33, %f22, %f32;
	cvt.rn.f32.u32 	%f34, %r23;
	sub.f32 	%f35, %f25, %f34;
	cvt.rn.f32.u32 	%f36, %r24;
	sub.f32 	%f37, %f28, %f36;
	mul.wide.u32 	%rd25, %r2, %r1;
	cvt.u64.u32 	%rd26, %r24;
	mul.lo.s64 	%rd27, %rd25, %rd26;
	mul.wide.u32 	%rd28, %r23, %r1;
	add.s64 	%rd29, %rd27, %rd28;
	mul.wide.u32 	%rd30, %r30, %r1;
	add.s64 	%rd31, %rd30, %rd27;
	cvt.u64.u32 	%rd32, %r33;
	mul.lo.s64 	%rd33, %rd25, %rd32;
	add.s64 	%rd34, %rd33, %rd28;
	add.s64 	%rd35, %rd33, %rd30;
	cvt.u64.u32 	%rd36, %r22;
	add.s64 	%rd37, %rd29, %rd36;
	shl.b64 	%rd38, %rd37, 1;
	add.s64 	%rd39, %rd22, %rd38;
	ld.global.nc.u16 	%rs1, [%rd39];
	cvt.rn.f32.u16 	%f38, %rs1;
	cvt.u64.u32 	%rd40, %r27;
	add.s64 	%rd41, %rd29, %rd40;
	shl.b64 	%rd42, %rd41, 1;
	add.s64 	%rd43, %rd22, %rd42;
	ld.global.nc.u16 	%rs2, [%rd43];
	cvt.rn.f32.u16 	%f39, %rs2;
	add.s64 	%rd44, %rd31, %rd36;
	shl.b64 	%rd45, %rd44, 1;
	add.s64 	%rd46, %rd22, %rd45;
	ld.global.nc.u16 	%rs3, [%rd46];
	cvt.rn.f32.u16 	%f40, %rs3;
	add.s64 	%rd47, %rd31, %rd40;
	shl.b64 	%rd48, %rd47, 1;
	add.s64 	%rd49, %rd22, %rd48;
	ld.global.nc.u16 	%rs4, [%rd49];
	cvt.rn.f32.u16 	%f41, %rs4;
	add.s64 	%rd50, %rd34, %rd36;
	shl.b64 	%rd51, %rd50, 1;
	add.s64 	%rd52, %rd22, %rd51;
	ld.global.nc.u16 	%rs5, [%rd52];
	cvt.rn.f32.u16 	%f42, %rs5;
	add.s64 	%rd53, %rd34, %rd40;
	shl.b64 	%rd54, %rd53, 1;
	add.s64 	%rd55, %rd22, %rd54;
	ld.global.nc.u16 	%rs6, [%rd55];
	cvt.rn.f32.u16 	%f43, %rs6;
	add.s64 	%rd56, %rd35, %rd36;
	shl.b64 	%rd57, %rd56, 1;
	add.s64 	%rd58, %rd22, %rd57;
	ld.global.nc.u16 	%rs7, [%rd58];
	cvt.rn.f32.u16 	%f44, %rs7;
	add.s64 	%rd59, %rd35, %rd40;
	shl.b64 	%rd60, %rd59, 1;
	add.s64 	%rd61, %rd22, %rd60;
	ld.global.nc.u16 	%rs8, [%rd61];
	cvt.rn.f32.u16 	%f45, %rs8;
	mov.f32 	%f46, 0f3F800000;
	sub.f32 	%f47, %f46, %f33;
	mul.f32 	%f48, %f33, %f39;
	fma.rn.f32 	%f49, %f47, %f38, %f48;
	mul.f32 	%f50, %f33, %f41;
	fma.rn.f32 	%f51, %f47, %f40, %f50;
	mul.f32 	%f52, %f33, %f43;
	fma.rn.f32 	%f53, %f47, %f42, %f52;
	mul.f32 	%f54, %f33, %f45;
	fma.rn.f32 	%f55, %f47, %f44, %f54;
	sub.f32 	%f56, %f46, %f35;
	mul.f32 	%f57, %f35, %f51;
	fma.rn.f32 	%f58, %f56, %f49, %f57;
	mul.f32 	%f59, %f35, %f55;
	fma.rn.f32 	%f60, %f56, %f53, %f59;
	sub.f32 	%f61, %f46, %f37;
	mul.f32 	%f62, %f37, %f60;
	fma.rn.f32 	%f63, %f61, %f58, %f62;
	max.f32 	%f64, %f63, %f19;
	mov.f32 	%f65, 0f477FFF00;
	min.f32 	%f66, %f64, %f65;
	add.f32 	%f67, %f66, 0f3F000000;
	cvt.rmi.f32.f32 	%f68, %f67;
	cvt.rzi.u32.f32 	%r34, %f68;
	cvta.to.global.u64 	%rd62, %rd12;
	shl.b64 	%rd63, %rd3, 1;
	add.s64 	%rd64, %rd62, %rd63;
	st.global.u16 	[%rd64], %r34;

$L__BB1_8:
	ret;
}
)PTX";

// Official SDK declarations supply the ABI; no runtime DLL is needed to run
// the Host path on a machine without an NVIDIA driver.
#define CUDA_FUNCTIONS(X) \
    X(init, cuInit) X(deviceGet, cuDeviceGet) X(uuid, cuDeviceGetUuid) X(luid, cuDeviceGetLuid) \
    X(pointerAttribute, cuPointerGetAttribute) X(addressRange, cuMemGetAddressRange) \
    X(pushContext, cuCtxPushCurrent) X(popContext, cuCtxPopCurrent) X(contextDevice, cuCtxGetDevice) \
    X(primaryContextRetain, cuDevicePrimaryCtxRetain) X(primaryContextRelease, cuDevicePrimaryCtxRelease) \
    X(memAlloc, cuMemAlloc) X(memGetInfo, cuMemGetInfo) \
    X(hostRegister, cuMemHostRegister) X(hostUnregister, cuMemHostUnregister) X(hostGetDevicePointer, cuMemHostGetDevicePointer) \
    X(streamCreate, cuStreamCreate) X(streamSync, cuStreamSynchronize) X(streamDestroy, cuStreamDestroy) \
    X(hostAlloc, cuMemHostAlloc) X(hostFree, cuMemFreeHost) X(copyDtoH, cuMemcpyDtoHAsync) X(copyHtoD, cuMemcpyHtoD_v2) \
    X(importMemory, cuImportExternalMemory) X(destroyMemory, cuDestroyExternalMemory) X(memoryFree, cuMemFree) \
    X(mapBuffer, cuExternalMemoryGetMappedBuffer) \
    X(importSemaphore, cuImportExternalSemaphore) X(destroySemaphore, cuDestroyExternalSemaphore) \
    X(mapArray, cuExternalMemoryGetMappedMipmappedArray) X(getArray, cuMipmappedArrayGetLevel) \
    X(destroyArray, cuMipmappedArrayDestroy) X(wait, cuWaitExternalSemaphoresAsync) \
    X(signal, cuSignalExternalSemaphoresAsync) X(copy3d, cuMemcpy3DAsync) \
    X(moduleLoadData, cuModuleLoadData) X(moduleUnload, cuModuleUnload) \
    X(moduleGetFunction, cuModuleGetFunction) X(launchKernel, cuLaunchKernel)

#define CUDA_STRING_IMPL(symbol) #symbol
#define CUDA_STRING(symbol) CUDA_STRING_IMPL(symbol)

struct Driver {
    HMODULE library = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    bool available = false;
#define CUDA_DECLARE(name, symbol) decltype(&::symbol) name = nullptr;
    CUDA_FUNCTIONS(CUDA_DECLARE)
#undef CUDA_DECLARE

    Driver() noexcept {
        if (!library)
            return;
        available = true;
#define CUDA_RESOLVE(name, symbol) \
        name = std::bit_cast<decltype(name)>(GetProcAddress(library, CUDA_STRING(symbol))); \
        available = available && name;
        CUDA_FUNCTIONS(CUDA_RESOLVE)
#undef CUDA_RESOLVE
    }

    ~Driver() { if (library) FreeLibrary(library); }
};
#undef CUDA_FUNCTIONS
#undef CUDA_STRING
#undef CUDA_STRING_IMPL

const Driver& driver() noexcept {
    static const Driver functions;
    return functions;
}

bool check(CUresult result, const char* where) noexcept {
    if (result == CUDA_SUCCESS)
        return true;
    qWarning("Volume3DCanvas: %s (CUDA driver result %d).", where, static_cast<int>(result));
    return false;
}

class ContextScope {
public:
    explicit ContextScope(CUcontext context) noexcept
        : pushed_(check(driver().pushContext(context), "push volume allocation context")) {}
    ~ContextScope() {
        if (pushed_) {
            CUcontext ignored = nullptr;
            check(driver().popContext(&ignored), "restore previous CUDA context");
        }
    }
    explicit operator bool() const noexcept { return pushed_; }
private:
    bool pushed_;
};

class VolumeHostReadback final : public HostReadback {
public:
    explicit VolumeHostReadback(const app::CudaVolumeView& view) noexcept : view_(view) {}

    ~VolumeHostReadback() override {
        if (!buffer_ && !stream_) return;
        const ContextScope scope(static_cast<CUcontext>(view_.context));
        if (!scope) return;
        if (stream_) {
            check(driver().streamSync(stream_), "join volume save readback");
            check(driver().streamDestroy(stream_), "destroy volume save stream");
        }
        if (buffer_) check(driver().hostFree(buffer_), "free volume save buffer");
    }

    bool initialize(std::size_t capacity) noexcept {
        if (!driver().available || !view_.context || !view_.deviceAddress || !capacity) return false;
        const ContextScope scope(static_cast<CUcontext>(view_.context));
        if (!scope) return false;
        capacity_ = capacity;
        return check(driver().hostAlloc(&buffer_, capacity_, 0), "allocate volume save buffer") &&
               check(driver().streamCreate(&stream_, CU_STREAM_NON_BLOCKING), "create volume save stream");
    }

    const char* data() const noexcept override { return static_cast<const char*>(buffer_); }

    bool copy(std::uint64_t offset, std::size_t byteLength) noexcept override {
        if (offset > view_.byteLength || byteLength > view_.byteLength - offset ||
            byteLength > capacity_) return false;
        const ContextScope scope(static_cast<CUcontext>(view_.context));
        if (!scope) return false;
        const bool copied = check(driver().copyDtoH(buffer_,
            static_cast<CUdeviceptr>(view_.deviceAddress + offset), byteLength, stream_), "read volume save chunk");
        const bool joined = check(driver().streamSync(stream_), "wait for volume save chunk");
        return copied && joined;
    }

private:
    app::CudaVolumeView view_;
    void* buffer_ = nullptr;
    CUstream stream_ = nullptr;
    std::size_t capacity_ = 0;
};

class BufferImportMapping final : public BufferMapping {
public:
    BufferImportMapping(CUcontext context, bool ownsPrimaryContext) noexcept
        : context_(context), ownsPrimaryContext_(ownsPrimaryContext) {}

    ~BufferImportMapping() override {
        drain();
        if (!context_) return;
        const auto& d = driver();
        {
            const ContextScope scope(context_);
            if (!scope)
                return;
            if (stream_) check(d.streamDestroy(stream_), "destroy shared volume CUDA stream");
            if (devicePointer_ && memory_) check(d.memoryFree(devicePointer_), "unmap shared Vulkan volume buffer");
            if (ready_) check(d.destroySemaphore(ready_), "destroy imported CUDA ready semaphore");
            if (writable_) check(d.destroySemaphore(writable_), "destroy imported Vulkan release semaphore");
            if (memory_) check(d.destroyMemory(memory_), "destroy imported shared volume buffer");
            if (hostRegistered_) check(d.hostUnregister(host_), "unregister shared system-memory volume");
        }
        if (ownsPrimaryContext_) check(d.primaryContextRelease(device_), "release shared volume CUDA context");
    }

    bool importDevice(int ordinal, void* memoryHandle, std::uint64_t allocationBytes,
                      void* writableSemaphoreHandle, void* readySemaphoreHandle) noexcept {
        if (!initializeContext(ordinal) || !memoryHandle || !allocationBytes ||
            !writableSemaphoreHandle || !readySemaphoreHandle)
            return false;
        const auto& d = driver();
        const ContextScope scope(context_);
        if (!scope)
            return false;
        CUDA_EXTERNAL_MEMORY_HANDLE_DESC memoryDesc{};
        memoryDesc.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32;
        memoryDesc.handle.win32.handle = memoryHandle;
        memoryDesc.size = allocationBytes;
        memoryDesc.flags = CUDA_EXTERNAL_MEMORY_DEDICATED;
        if (!check(d.importMemory(&memory_, &memoryDesc), "import shared Vulkan volume buffer"))
            return false;
        if (!importSemaphore(writableSemaphoreHandle, &writable_, "import Vulkan volume release semaphore") ||
            !importSemaphore(readySemaphoreHandle, &ready_, "import CUDA volume ready semaphore"))
            return false;
        return mapImportedBuffer(allocationBytes) &&
               check(d.streamCreate(&stream_, CU_STREAM_NON_BLOCKING), "create shared volume CUDA stream");
    }

    bool registerHost(int ordinal, void* host, std::uint64_t byteLength, void* writableSemaphoreHandle,
                      void* readySemaphoreHandle) noexcept {
        if (!initializeContext(ordinal) || !host || !byteLength || !writableSemaphoreHandle || !readySemaphoreHandle ||
            byteLength > static_cast<std::uint64_t>(static_cast<std::size_t>(-1)))
            return false;
        const auto& d = driver();
        const ContextScope scope(context_);
        if (!scope)
            return false;
        if (!check(d.hostRegister(host, static_cast<std::size_t>(byteLength),
                                  CU_MEMHOSTREGISTER_DEVICEMAP | CU_MEMHOSTREGISTER_PORTABLE),
                    "register shared system-memory volume with CUDA"))
            return false;
        hostRegistered_ = true;
        host_ = host;
        if (!importSemaphore(writableSemaphoreHandle, &writable_, "import Vulkan volume release semaphore") ||
            !importSemaphore(readySemaphoreHandle, &ready_, "import CUDA volume ready semaphore"))
            return false;
        return check(d.hostGetDevicePointer(&devicePointer_, host, 0),
                     "map shared system-memory volume into CUDA") &&
               check(d.streamCreate(&stream_, CU_STREAM_NON_BLOCKING), "create shared volume CUDA stream");
    }

    void* devicePointer() const noexcept override {
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(devicePointer_));
    }
    void* hostPointer() const noexcept override { return host_; }
    void* context() const noexcept override { return context_; }

    bool drain() noexcept override {
        if (!stream_ || !context_) return true;
        const ContextScope scope(context_);
        return scope && check(driver().streamSync(stream_), "drain shared volume CUDA stream");
    }

    bool waitWritable() noexcept override {
        if (!stream_ || !context_)
            return false;
        const ContextScope scope(context_);
        if (!scope)
            return false;
        if (writable_) {
            CUDA_EXTERNAL_SEMAPHORE_WAIT_PARAMS params{};
            if (!check(driver().wait(&writable_, &params, 1, stream_), "wait for Vulkan shared volume release"))
                return false;
        }
        return check(driver().streamSync(stream_), "join shared volume writable wait");
    }

    bool signalReady() noexcept override {
        if (!stream_ || !ready_ || !context_)
            return false;
        const ContextScope scope(context_);
        if (!scope)
            return false;
        CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS params{};
        return check(driver().signal(&ready_, &params, 1, stream_), "signal shared volume ready") &&
               check(driver().streamSync(stream_), "join shared volume ready signal");
    }

private:
    bool mapImportedBuffer(std::uint64_t bytes) noexcept {
        CUDA_EXTERNAL_MEMORY_BUFFER_DESC bufferDesc{};
        bufferDesc.size = bytes;
        return check(driver().mapBuffer(&devicePointer_, memory_, &bufferDesc),
                     "map shared Vulkan volume buffer");
    }

    bool initializeContext(int ordinal) noexcept {
        const auto& d = driver();
        CUdevice device = -1;
        if (ordinal < 0 || !d.available || !check(d.init(0), "initialize CUDA driver") ||
            !check(d.deviceGet(&device, ordinal), "select shared volume CUDA device") ||
            !check(d.primaryContextRetain(&context_, device), "retain shared volume CUDA context"))
            return false;
        device_ = device;
        ownsPrimaryContext_ = true;
        return true;
    }

    bool importSemaphore(void* handle, CUexternalSemaphore* semaphore, const char* operation) noexcept {
        CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC desc{};
        desc.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32;
        desc.handle.win32.handle = handle;
        return check(driver().importSemaphore(semaphore, &desc), operation);
    }

    CUcontext context_ = nullptr;
    CUdevice device_ = -1;
    CUdeviceptr devicePointer_ = 0;
    CUexternalMemory memory_ = nullptr;
    CUexternalSemaphore writable_ = nullptr;
    CUexternalSemaphore ready_ = nullptr;
    CUstream stream_ = nullptr;
    void* host_ = nullptr;
    bool hostRegistered_ = false;
    bool ownsPrimaryContext_ = false;
};

class ImageTransfer final : public Transfer {
public:
    explicit ImageTransfer(app::CudaVolumeRef source) : owner_(source) {}

    ~ImageTransfer() override {
        // The renderer must not destroy a transfer that couldn't prove drain.
        Q_ASSERT(!pending_);
        if (!stream_ && !mapped_ && !ready_ && !released_ && !memory_)
            return;
        const auto& d = driver();
        const ContextScope scope(context());
        if (!scope)
            return; // Context lost/unavailable; driver owns further teardown.
        if (stream_) check(d.streamDestroy(stream_), "destroy volume CUDA stream");
        if (mapped_) check(d.destroyArray(mapped_), "unmap imported volume image");
        if (ready_) check(d.destroySemaphore(ready_), "destroy imported ready semaphore");
        if (released_) check(d.destroySemaphore(released_), "destroy imported release semaphore");
        if (memory_) check(d.destroyMemory(memory_), "destroy imported volume memory");
    }

    bool open(void* memory, void* released, void* ready, std::uint64_t allocationBytes) noexcept {
        const auto& d = driver();
        const auto& view = *owner_.view();
        const auto address = static_cast<CUdeviceptr>(view.deviceAddress);
        const ContextScope scope(context());
        if (!scope)
            return false;
        CUcontext sourceContext = nullptr;
        CUdevice ordinal = -1;
        unsigned type = 0, managed = 0;
        CUdeviceptr base = 0;
        std::size_t bytes = 0;
        if (!check(d.contextDevice(&ordinal), "read CUDA context device") || ordinal != view.deviceOrdinal ||
            !check(d.pointerAttribute(&sourceContext, CU_POINTER_ATTRIBUTE_CONTEXT, address), "read CUDA source context") ||
            sourceContext != context() ||
            !check(d.pointerAttribute(&type, CU_POINTER_ATTRIBUTE_MEMORY_TYPE, address), "read CUDA source type") ||
            type != CU_MEMORYTYPE_DEVICE ||
            !check(d.pointerAttribute(&managed, CU_POINTER_ATTRIBUTE_IS_MANAGED, address), "check CUDA source ownership") ||
            managed || !check(d.addressRange(&base, &bytes, address), "query CUDA volume allocation range") ||
            address < base || address - base >= bytes || view.byteLength > bytes - (address - base))
            return false;

        CUDA_EXTERNAL_MEMORY_HANDLE_DESC desc{};
        desc.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32;
        desc.handle.win32.handle = memory;
        desc.size = allocationBytes;
        desc.flags = CUDA_EXTERNAL_MEMORY_DEDICATED;
        if (!check(d.importMemory(&memory_, &desc), "import Vulkan volume image in CUDA"))
            return false;

        CUDA_EXTERNAL_MEMORY_MIPMAPPED_ARRAY_DESC array{};
        const auto dims = view.geometry.sizeXYZ;
        array.arrayDesc.Width = dims[0];
        array.arrayDesc.Height = dims[1];
        array.arrayDesc.Depth = dims[2];
        array.arrayDesc.Format = view.scalarType == vg::imaging::ScalarType::Float16 ? CU_AD_FORMAT_HALF
            : view.scalarType == vg::imaging::ScalarType::UInt16 ? CU_AD_FORMAT_UNSIGNED_INT16
                                                                 : CU_AD_FORMAT_FLOAT;
        array.arrayDesc.NumChannels = 1;
        array.numLevels = 1;
        if (!check(d.mapArray(&mapped_, memory_, &array), "map imported CUDA volume array") ||
            !check(d.getArray(&array_, mapped_, 0), "get CUDA volume array mip level"))
            return false;

        CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC signal{};
        signal.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32;
        signal.handle.win32.handle = released;
        if (!check(d.importSemaphore(&released_, &signal), "import Vulkan release semaphore"))
            return false;
        signal.handle.win32.handle = ready;
        return check(d.importSemaphore(&ready_, &signal), "import CUDA ready semaphore") &&
               check(d.streamCreate(&stream_, CU_STREAM_NON_BLOCKING), "create private CUDA upload stream");
    }

    Result copy(std::stop_token stop) noexcept override {
        if (stop.stop_requested())
            return Result::Cancelled;
        const auto& d = driver();
        const ContextScope scope(context());
        if (!scope)
            return Result::Failed;

        const auto& view = *owner_.view();
        const auto dims = view.geometry.sizeXYZ;
        const std::size_t scalarBytes = vg::imaging::ScalarTypeSize(view.scalarType);
        CUDA_MEMCPY3D copy{};
        copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
        copy.srcDevice = static_cast<CUdeviceptr>(view.deviceAddress);
        copy.srcPitch = static_cast<std::size_t>(dims[0]) * scalarBytes;
        copy.srcHeight = dims[1];
        copy.dstMemoryType = CU_MEMORYTYPE_ARRAY;
        copy.dstArray = array_;
        copy.WidthInBytes = copy.srcPitch;
        copy.Height = dims[1];
        copy.Depth = dims[2];

        CUDA_EXTERNAL_SEMAPHORE_WAIT_PARAMS wait{};
        CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS signal{};
        // Vulkan has already joined the release submit. No wait can be left
        // pending on an unsignalled Vulkan semaphore on a cancellation path.
        pending_ = true;
        const bool issued = check(d.wait(&released_, &wait, 1, stream_), "wait for Vulkan image release") &&
                            check(d.copy3d(&copy, stream_), "copy resident CUDA volume to Vulkan image");
        const bool signalled = issued && !stop.stop_requested() &&
                               check(d.signal(&ready_, &signal, 1, stream_), "signal CUDA image ready");
        if (!join())
            return Result::Failed;
        if (stop.stop_requested())
            return Result::Cancelled;
        return signalled ? Result::Ready : Result::Failed;
    }

    bool drain() noexcept override {
        if (!pending_)
            return true;
        const ContextScope scope(context());
        return scope && join();
    }

private:
    CUcontext context() const noexcept { return static_cast<CUcontext>(owner_.view()->context); }

    bool join() noexcept {
        if (check(driver().streamSync(stream_), "join CUDA volume upload")) {
            pending_ = false;
            return true;
        }
        // An unfamiliar asynchronous failure is not proof that a transfer is
        // done. The renderer keeps the imports and the allocation owner pinned.
        return false;
    }

    app::CudaVolumeRef owner_;
    CUexternalMemory memory_ = nullptr;
    CUexternalSemaphore released_ = nullptr;
    CUexternalSemaphore ready_ = nullptr;
    CUmipmappedArray mapped_ = nullptr;
    CUarray array_ = nullptr;
    CUstream stream_ = nullptr;
    bool pending_ = false;
};

class StandaloneCudaStorage final : public vg::app::VolumeResource {
public:
    StandaloneCudaStorage() noexcept = default;
    StandaloneCudaStorage(const StandaloneCudaStorage&) = delete;
    StandaloneCudaStorage& operator=(const StandaloneCudaStorage&) = delete;

    ~StandaloneCudaStorage() override {
        const auto& d = driver();
        if (context_) {
            const ContextScope scope(context_);
            if (scope) {
                if (hostRegistered_ && host_)
                    check(d.hostUnregister(host_), "unregister standalone CUDA host volume");
                else if (devicePtr_)
                    check(d.memoryFree(devicePtr_), "free standalone CUDA device volume");
            }
            if (ownsPrimaryContext_)
                check(d.primaryContextRelease(device_), "release standalone CUDA primary context");
        }
        if (host_)
            _aligned_free(host_);
    }

    bool allocate(int ordinal, std::uint64_t byteLength, std::string* diagnostic = nullptr) noexcept {
        const auto& d = driver();
        if (ordinal < 0 || !byteLength || !d.available)
            return false;
        if (!check(d.init(0), "initialize CUDA driver") ||
            !check(d.deviceGet(&device_, ordinal), "select standalone CUDA device") ||
            !check(d.primaryContextRetain(&context_, device_), "retain standalone CUDA primary context"))
            return false;
        ownsPrimaryContext_ = true;

        const ContextScope scope(context_);
        if (!scope)
            return false;

        // 1. Prefer native CUDA VRAM (cuMemAlloc is not capped at Vulkan's WDDM 4 GiB limit).
        std::size_t freeBytes = 0;
        std::size_t totalBytes = 0;
        const bool gotVramInfo = d.memGetInfo(&freeBytes, &totalBytes) == CUDA_SUCCESS;
        const std::uint64_t usableVram = (gotVramInfo && freeBytes > kFdkWorkspaceReserveBytes)
            ? (static_cast<std::uint64_t>(freeBytes) - kFdkWorkspaceReserveBytes) : 0ull;
        if (gotVramInfo &&
            byteLength <= std::numeric_limits<std::size_t>::max() &&
            byteLength <= usableVram) {
            if (d.memAlloc(&devicePtr_, static_cast<std::size_t>(byteLength)) == CUDA_SUCCESS && devicePtr_) {
                systemMemory_ = false;
                return true;
            }
        }

        // 2. Fall back to single-pinned CUDA system memory ONLY when plenty of
        //    physical RAM remains and the allocation stays within WDDM's safe
        //    shared GPU memory budget (over-pinning RAM poisons the CUDA context).
        MEMORYSTATUSEX memStatus{};
        memStatus.dwLength = sizeof(memStatus);
        std::uint64_t safeHostPinBudget = 0;
        if (GlobalMemoryStatusEx(&memStatus)) {
            const std::uint64_t availAfterReserve = memStatus.ullAvailPhys > kHostPinSafetyReserveBytes
                ? (memStatus.ullAvailPhys - kHostPinSafetyReserveBytes) : 0ull;
            // Windows WDDM caps shared GPU memory at ~50% of physical RAM; stay safely below it.
            const std::uint64_t wddmSafeCap = static_cast<std::uint64_t>(static_cast<double>(memStatus.ullTotalPhys) * 0.45);
            safeHostPinBudget = std::min(availAfterReserve, wddmSafeCap);
        }
        if (byteLength > safeHostPinBudget ||
            byteLength > std::numeric_limits<std::size_t>::max() - (kHostAllocationAlignment - 1)) {
            if (diagnostic) {
                char buf[256]{};
                std::snprintf(buf, sizeof(buf),
                    "体数据需要 %.2f GiB，超出当前可用显存预算（%.2f GiB）与安全系统内存锁页预算（%.2f GiB）；请缩小体素尺寸或改用 UInt16 输出。",
                    byteLength / 1073741824.0, usableVram / 1073741824.0, safeHostPinBudget / 1073741824.0);
                *diagnostic = buf;
            }
            return false;
        }
        const std::size_t alignedBytes = ((static_cast<std::size_t>(byteLength) + kHostAllocationAlignment - 1) /
                                          kHostAllocationAlignment) * kHostAllocationAlignment;
        host_ = _aligned_malloc(alignedBytes, kHostAllocationAlignment);
        if (!host_)
            return false;
        if (!check(d.hostRegister(host_, alignedBytes,
                                  CU_MEMHOSTREGISTER_DEVICEMAP | CU_MEMHOSTREGISTER_PORTABLE),
                   "register standalone CUDA system-memory volume"))
            return false;
        hostRegistered_ = true;
        if (!check(d.hostGetDevicePointer(&devicePtr_, host_, 0),
                   "map standalone CUDA system-memory volume"))
            return false;
        systemMemory_ = true;
        return true;
    }

    void* devicePointer() const noexcept {
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(devicePtr_));
    }
    void* hostPointer() const noexcept { return host_; }
    void* context() const noexcept { return context_; }
    bool systemMemory() const noexcept { return systemMemory_; }

private:
    CUdevice device_ = -1;
    CUcontext context_ = nullptr;
    CUdeviceptr devicePtr_ = 0;
    void* host_ = nullptr;
    bool hostRegistered_ = false;
    bool systemMemory_ = false;
    bool ownsPrimaryContext_ = false;
};

bool downsampleOnGpu(const app::CudaVolumeView& source, const std::array<std::uint32_t, 3>& proxyDims,
                     void* dstDevicePointer) noexcept {
    const auto& d = driver();
    if (!d.available || !source.context || !source.deviceAddress || !dstDevicePointer)
        return false;
    const bool isUInt16 = source.scalarType == vg::imaging::ScalarType::UInt16;
    if (!isUInt16 && source.scalarType != vg::imaging::ScalarType::Float32)
        return false;

    const ContextScope scope(static_cast<CUcontext>(source.context));
    if (!scope)
        return false;

    CUmodule module = nullptr;
    if (!check(d.moduleLoadData(&module, kDownsamplePtx), "load 3D proxy downsample PTX module"))
        return false;

    bool ok = false;
    CUstream stream = nullptr;
    CUfunction function = nullptr;
    if (check(d.moduleGetFunction(&function, module, isUInt16 ? "downsample_u16" : "downsample_f32"),
              "resolve 3D proxy downsample kernel") &&
        check(d.streamCreate(&stream, CU_STREAM_NON_BLOCKING), "create 3D proxy downsample stream")) {
        std::uint64_t srcPtr = source.deviceAddress;
        std::uint64_t dstPtr = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(dstDevicePointer));
        std::uint32_t sx = source.geometry.sizeXYZ[0];
        std::uint32_t sy = source.geometry.sizeXYZ[1];
        std::uint32_t sz = source.geometry.sizeXYZ[2];
        std::uint32_t dx = proxyDims[0];
        std::uint32_t dy = proxyDims[1];
        std::uint32_t dz = proxyDims[2];
        const std::uint64_t total = static_cast<std::uint64_t>(dx) * dy * dz;
        constexpr unsigned int kThreads = 256;
        const unsigned int blocks = static_cast<unsigned int>((total + kThreads - 1) / kThreads);
        void* args[] = {&srcPtr, &dstPtr, &sx, &sy, &sz, &dx, &dy, &dz};
        ok = check(d.launchKernel(function, blocks, 1, 1, kThreads, 1, 1, 0, stream, args, nullptr),
                   "launch 3D proxy downsample kernel") &&
             check(d.streamSync(stream), "synchronize 3D proxy downsample kernel");
    }
    if (stream)
        check(d.streamDestroy(stream), "destroy 3D proxy downsample stream");
    check(d.moduleUnload(module), "unload 3D proxy downsample module");
    return ok;
}

template <typename Scalar>
void downsampleSlicePairCpu(const Scalar* slice0, const Scalar* slice1, float tz,
                            std::uint32_t sx, std::uint32_t sy,
                            std::uint32_t dx, std::uint32_t dy,
                            Scalar* dstSlice) noexcept {
    const float scaleX = static_cast<float>(sx) / static_cast<float>(dx);
    const float scaleY = static_cast<float>(sy) / static_cast<float>(dy);
    const float maxX = static_cast<float>(sx - 1u);
    const float maxY = static_cast<float>(sy - 1u);
    for (std::uint32_t oy = 0; oy < dy; ++oy) {
        const float fy = std::clamp((static_cast<float>(oy) + 0.5f) * scaleY - 0.5f, 0.0f, maxY);
        const std::uint32_t y0 = static_cast<std::uint32_t>(std::floor(fy));
        const std::uint32_t y1 = y0 + 1u < sy ? y0 + 1u : y0;
        const float ty = fy - static_cast<float>(y0);
        const std::size_t row0 = static_cast<std::size_t>(y0) * sx;
        const std::size_t row1 = static_cast<std::size_t>(y1) * sx;
        Scalar* dstRow = dstSlice + static_cast<std::size_t>(oy) * dx;
        for (std::uint32_t ox = 0; ox < dx; ++ox) {
            const float fx = std::clamp((static_cast<float>(ox) + 0.5f) * scaleX - 0.5f, 0.0f, maxX);
            const std::uint32_t x0 = static_cast<std::uint32_t>(std::floor(fx));
            const std::uint32_t x1 = x0 + 1u < sx ? x0 + 1u : x0;
            const float tx = fx - static_cast<float>(x0);
            const float c000 = static_cast<float>(slice0[row0 + x0]);
            const float c100 = static_cast<float>(slice0[row0 + x1]);
            const float c010 = static_cast<float>(slice0[row1 + x0]);
            const float c110 = static_cast<float>(slice0[row1 + x1]);
            const float c001 = static_cast<float>(slice1[row0 + x0]);
            const float c101 = static_cast<float>(slice1[row0 + x1]);
            const float c011 = static_cast<float>(slice1[row1 + x0]);
            const float c111 = static_cast<float>(slice1[row1 + x1]);
            const float c00 = c000 * (1.0f - tx) + c100 * tx;
            const float c10 = c010 * (1.0f - tx) + c110 * tx;
            const float c01 = c001 * (1.0f - tx) + c101 * tx;
            const float c11 = c011 * (1.0f - tx) + c111 * tx;
            const float c0 = c00 * (1.0f - ty) + c10 * ty;
            const float c1 = c01 * (1.0f - ty) + c11 * ty;
            const float val = c0 * (1.0f - tz) + c1 * tz;
            if constexpr (std::is_same_v<Scalar, std::uint16_t>) {
                const float clamped = std::clamp(val, 0.0f, 65535.0f);
                dstRow[ox] = static_cast<std::uint16_t>(std::floor(clamped + 0.5f));
            } else {
                dstRow[ox] = val;
            }
        }
    }
}

bool downsampleOnCpuFallback(const app::CudaVolumeView& source, const std::array<std::uint32_t, 3>& proxyDims,
                             void* dstDevicePointer, void* dstHostPointer, bool dstSystemMemory) noexcept {
    try {
        const auto sx = source.geometry.sizeXYZ[0];
        const auto sy = source.geometry.sizeXYZ[1];
        const auto sz = source.geometry.sizeXYZ[2];
        const auto dx = proxyDims[0];
        const auto dy = proxyDims[1];
        const auto dz = proxyDims[2];
        const bool isUInt16 = source.scalarType == vg::imaging::ScalarType::UInt16;
        if (!isUInt16 && source.scalarType != vg::imaging::ScalarType::Float32)
            return false;
        const std::size_t scalarBytes = isUInt16 ? sizeof(std::uint16_t) : sizeof(float);
        const std::uint64_t dstPlaneBytes = static_cast<std::uint64_t>(dx) * dy * scalarBytes;
        const std::uint64_t dstTotalBytes = dstPlaneBytes * dz;
        const std::uint64_t srcPlaneBytes = static_cast<std::uint64_t>(sx) * sy * scalarBytes;

        std::vector<std::uint8_t> staging;
        std::uint8_t* dstBase = nullptr;
        if (dstSystemMemory && dstHostPointer) {
            dstBase = static_cast<std::uint8_t*>(dstHostPointer);
        } else {
            staging.resize(static_cast<std::size_t>(dstTotalBytes));
            dstBase = staging.data();
        }

        const bool directHost = source.systemMemory && source.hostAddress != 0;
        const auto* srcHostBase = directHost ? reinterpret_cast<const std::uint8_t*>(source.hostAddress) : nullptr;
        std::vector<std::uint8_t> cacheA, cacheB;
        std::uint32_t cachedZ0 = ~0u, cachedZ1 = ~0u;
        CUstream stream = nullptr;
        const auto& d = driver();
        const auto cleanupStream = [&]() noexcept {
            if (stream && source.context) {
                const ContextScope scope(static_cast<CUcontext>(source.context));
                if (scope) check(d.streamDestroy(stream), "destroy proxy fallback stream");
            }
            stream = nullptr;
        };
        if (!directHost) {
            if (!d.available || !source.context || !source.deviceAddress)
                return false;
            const ContextScope scope(static_cast<CUcontext>(source.context));
            if (!scope || !check(d.streamCreate(&stream, CU_STREAM_NON_BLOCKING), "create proxy fallback stream"))
                return false;
            cacheA.resize(static_cast<std::size_t>(srcPlaneBytes));
            cacheB.resize(static_cast<std::size_t>(srcPlaneBytes));
        }

        const auto fetchSlice = [&](std::uint32_t z, std::vector<std::uint8_t>& buffer,
                                    std::uint32_t& cachedZ) -> const std::uint8_t* {
            if (directHost)
                return srcHostBase + static_cast<std::uint64_t>(z) * srcPlaneBytes;
            if (cachedZ == z)
                return buffer.data();
            const ContextScope scope(static_cast<CUcontext>(source.context));
            if (!scope) return nullptr;
            const auto offset = static_cast<std::uint64_t>(z) * srcPlaneBytes;
            if (!check(d.copyDtoH(buffer.data(), static_cast<CUdeviceptr>(source.deviceAddress + offset),
                                  static_cast<std::size_t>(srcPlaneBytes), stream), "read proxy fallback Z slice") ||
                !check(d.streamSync(stream), "join proxy fallback Z slice"))
                return nullptr;
            cachedZ = z;
            return buffer.data();
        };

        const float scaleZ = static_cast<float>(sz) / static_cast<float>(dz);
        const float maxZ = static_cast<float>(sz - 1u);
        for (std::uint32_t oz = 0; oz < dz; ++oz) {
            const float fz = std::clamp((static_cast<float>(oz) + 0.5f) * scaleZ - 0.5f, 0.0f, maxZ);
            const std::uint32_t z0 = static_cast<std::uint32_t>(std::floor(fz));
            const std::uint32_t z1 = z0 + 1u < sz ? z0 + 1u : z0;
            const float tz = fz - static_cast<float>(z0);
            const std::uint8_t* s0 = fetchSlice(z0, cacheA, cachedZ0);
            const std::uint8_t* s1 = z1 == z0 ? s0 : fetchSlice(z1, cacheB, cachedZ1);
            if (!s0 || !s1) {
                cleanupStream();
                return false;
            }
            std::uint8_t* dstSlice = dstBase + static_cast<std::uint64_t>(oz) * dstPlaneBytes;
            if (isUInt16) {
                downsampleSlicePairCpu(reinterpret_cast<const std::uint16_t*>(s0),
                                       reinterpret_cast<const std::uint16_t*>(s1),
                                       tz, sx, sy, dx, dy, reinterpret_cast<std::uint16_t*>(dstSlice));
            } else {
                downsampleSlicePairCpu(reinterpret_cast<const float*>(s0),
                                       reinterpret_cast<const float*>(s1),
                                       tz, sx, sy, dx, dy, reinterpret_cast<float*>(dstSlice));
            }
        }
        cleanupStream();

        if (!dstSystemMemory) {
            if (!d.available || !source.context || !dstDevicePointer)
                return false;
            const ContextScope scope(static_cast<CUcontext>(source.context));
            if (!scope)
                return false;
            if (!check(d.copyHtoD(static_cast<CUdeviceptr>(reinterpret_cast<std::uintptr_t>(dstDevicePointer)),
                                  staging.data(), static_cast<std::size_t>(dstTotalBytes)),
                       "upload 3D proxy buffer"))
                return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace

bool deviceId(int ordinal, DeviceId& id) noexcept {
    const auto& d = driver();
    CUdevice device;
    CUuuid uuid{};
    if (ordinal < 0 || !d.available || d.init(0) != CUDA_SUCCESS || d.deviceGet(&device, ordinal) != CUDA_SUCCESS ||
        d.uuid(&uuid, device) != CUDA_SUCCESS || d.luid(id.luid.data(), &id.nodeMask, device) != CUDA_SUCCESS)
        return false;
    static_assert(sizeof(uuid.bytes) == std::tuple_size_v<decltype(id.uuid)>);
    std::memcpy(id.uuid.data(), uuid.bytes, sizeof(uuid.bytes));
    return id.nodeMask != 0 && (id.nodeMask & (id.nodeMask - 1)) == 0;
}

std::unique_ptr<HostReadback> createHostReadback(app::CudaVolumeRef volume, std::size_t capacity) {
    if (!volume) return {};
    auto readback = std::make_unique<VolumeHostReadback>(*volume.view());
    if (!readback->initialize(capacity)) return {};
    return readback;
}

std::unique_ptr<BufferMapping> importBuffer(int ordinal, void* memoryHandle, std::uint64_t allocationBytes,
                                            void* writableSemaphoreHandle, void* readySemaphoreHandle) {
    auto mapping = std::make_unique<BufferImportMapping>(nullptr, false);
    if (!mapping->importDevice(ordinal, memoryHandle, allocationBytes, writableSemaphoreHandle, readySemaphoreHandle))
        return {};
    return mapping;
}

std::unique_ptr<Transfer> importImage(app::CudaVolumeRef volume, void* memory, void* released,
                                      void* ready, std::uint64_t allocationBytes) {
    auto transfer = std::make_unique<ImageTransfer>(volume);
    if (!transfer->open(memory, released, ready, allocationBytes))
        return {};
    return transfer;
}

bool uploadSharedHost(app::SharedVolumeOutput& output, const void* host, std::uint64_t byteLength) noexcept {
    if (!host || !output.devicePointer || byteLength == 0 || byteLength > output.byteLength)
        return false;
    bool copied = false;
    if (output.systemMemory) {
        if (!output.hostPointer)
            return false;
        std::memcpy(output.hostPointer, host, static_cast<std::size_t>(byteLength));
        copied = true;
    } else {
        const ContextScope scope(static_cast<CUcontext>(output.context));
        if (!scope)
            return false;
        copied = check(driver().copyHtoD(
                           static_cast<CUdeviceptr>(reinterpret_cast<std::uintptr_t>(output.devicePointer)),
                           host, static_cast<std::size_t>(byteLength)),
                       "copy host volume into shared CUDA buffer");
    }
    return copied;
}

bool createStandaloneOutput(int ordinal, std::uint64_t byteLength,
                            app::SharedVolumeOutput& output,
                            std::string* diagnostic) noexcept {
    output.reset();
    if (diagnostic) diagnostic->clear();
    try {
        auto storage = std::make_unique<StandaloneCudaStorage>();
        if (!storage->allocate(ordinal, byteLength, diagnostic))
            return false;
        output.devicePointer = storage->devicePointer();
        output.hostPointer = storage->hostPointer();
        output.byteLength = byteLength;
        output.deviceOrdinal = ordinal;
        output.context = storage->context();
        output.systemMemory = storage->systemMemory();
        output.owner = std::move(storage);
        return true;
    } catch (...) {
        output.reset();
        return false;
    }
}

std::array<std::uint32_t, 3> computeProxyDimensions(const std::array<std::uint32_t, 3>& sourceDims,
                                                    std::size_t scalarBytes,
                                                    std::uint64_t budgetBytes) noexcept {
    if (!sourceDims[0] || !sourceDims[1] || !sourceDims[2] || !scalarBytes || budgetBytes < scalarBytes)
        return {0u, 0u, 0u};
    const std::uint64_t maxVoxels = budgetBytes / scalarBytes;
    const std::uint64_t totalVoxels = static_cast<std::uint64_t>(sourceDims[0]) * sourceDims[1] * sourceDims[2];
    if (totalVoxels <= maxVoxels)
        return sourceDims;
    const double scale = std::cbrt(static_cast<double>(maxVoxels) / static_cast<double>(totalVoxels));
    std::array<std::uint32_t, 3> dims{};
    for (std::size_t i = 0; i < 3; ++i) {
        const double scaled = std::floor(static_cast<double>(sourceDims[i]) * scale);
        dims[i] = static_cast<std::uint32_t>(std::clamp(scaled, 1.0, static_cast<double>(sourceDims[i])));
    }
    while (static_cast<std::uint64_t>(dims[0]) * dims[1] * dims[2] > maxVoxels) {
        std::size_t largest = 0;
        for (std::size_t i = 1; i < 3; ++i)
            if (dims[i] > dims[largest]) largest = i;
        if (dims[largest] <= 1u)
            break;
        --dims[largest];
    }
    return dims;
}

bool downsampleToSharedProxy(const app::CudaVolumeView& source,
                             const std::array<std::uint32_t, 3>& proxyDims,
                             void* dstDevicePointer,
                             void* dstHostPointer,
                             bool dstSystemMemory) noexcept {
    if (!proxyDims[0] || !proxyDims[1] || !proxyDims[2] ||
        !source.geometry.sizeXYZ[0] || !source.geometry.sizeXYZ[1] || !source.geometry.sizeXYZ[2])
        return false;
    if (dstDevicePointer && downsampleOnGpu(source, proxyDims, dstDevicePointer))
        return true;
    return downsampleOnCpuFallback(source, proxyDims, dstDevicePointer, dstHostPointer, dstSystemMemory);
}

} // namespace vg::volume3d::cuda
#endif
