# 020. Improve assertion diagnostics

Status: Implemented

## Outcome and scope

Assertion output should identify the failing call site and provide the values
needed to reproduce the failure in Visual Studio or a saved log.

## Acceptance criteria

- Preserve the source file, line, function, expression, and formatted message already emitted by Debug assertions.
- For D3D12 failures, include the operation and HRESULT. For descriptor exhaustion,
  include a readable heap type, capacity, used and free counts, and requested count.
- Preserve the existing break and early-return behavior, and avoid evaluating
  diagnostic arguments when the assertion succeeds.
- Reproduce representative failures and check output in the Debug configuration.

## Behavior

- Debug D3D12 checks report the failed operation, the HRESULT in hexadecimal,
  the available Windows error description, and the call site. An explicit
  operation name also preserves the checked expression in the output.
- CPU descriptor pools report heap type, capacity, used and free descriptors,
  and requested count in the allocation assertion.
- A shader-visible allocation that still fails after reclamation reports the
  same counts plus the largest contiguous free range. This distinguishes
  fragmentation from insufficient free space. In-flight descriptors count as
  used until the allocator reclaims them.

## Verification

- `engine/BorealEngine.slnx` built successfully in Debug x64 with MSBuild.
- Debug x64, MSVC and D3D12 WARP. Forced `CreateDescriptorHeap` to return
  `0x80004002` by requesting an incompatible interface. The debugger received
  the operation, HRESULT, description, function, file and line. A two-slot RTV
  pool reported `capacity=2, used=2, free=0, requested=1` on the third allocation.
- A shader-visible heap with two free ranges of two slots rejected a three-slot
  allocation and reported four free descriptors with a largest range of two.
  Reclaiming the intervening allocation let the full heap be allocated again.
- The engine's Debug D3D12 command list emitted one fragmentation warning for
  two failed descriptor table binds. The logged counts matched the reserved
  ranges in the shader-visible heap on a GeForce RTX 3070 Ti Laptop GPU.
- The WARP probe checked assertion breakpoints and early returns in Debug,
  early returns in Release, and lazy diagnostic arguments on success.
