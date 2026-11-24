# 020. Improve assertion diagnostics

Status: Open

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
