# Agent rules

These rules apply to every agent working in this repository and in its sibling `../velk`, when writing code and when reviewing it.

## Architecture before code

Velk is a framework for many applications, not for one demo or one feature. Every new feature is designed for a clean, simple architecture before any code is written. Performance mostly follows from the architecture.

Before implementing a feature, write a short note that answers:

1. Where does it live: which repository, which module, which subsystem owns it?
2. What does it own: data, GPU memory, descriptor bindings, passes?
3. What interfaces does it add or change, and do they serve more than this one feature?
4. What does it read or write that another subsystem owns?
5. What would removing it touch?
6. What is the simplest version with the right shape?

A new GPU resource, binding slot, core interface, or a reference from one subsystem's data into another's is agreed in review before it is coded.

## Ownership

- Each subsystem owns its GPU memory: its own arena (an `IRenderBackend` global buffer slot) and the shader include that declares its binding. A feature never takes a region of another subsystem's arena because that buffer is already bound.
- A word stored in one subsystem's memory that indexes another subsystem's arena says which arena it indexes, in the layout header that defines it.
- Shaders declare set 1 bindings through their subsystem's include, never with `layout(set = 1, binding = N)` written by hand.

Code that does not follow these rules yet is being moved under them; new code follows them.

The build checks:

- `IGpuResourceManager::shared_arena(slot, owner, ...)` is the only way to an arena, and a slot has one owner: a second owner gets null and an error. Other subsystems take a slot's buffer with `shared_buffer(slot)`, which cannot allocate, and its arena with `shared_view(slot)`, a const arena they can read on the CPU and take the buffer of, but cannot allocate from or write.
- `tools/check_set1_bindings.cmake` fails the build when slots 16 to 20 of set 1 are declared anywhere but the subsystem include `tools/set1_bindings.txt` names for each slot.

## Review

Reviewers check the architecture first, then correctness. Reject:

- a resource, binding, pass or struct field borrowed from another subsystem for convenience;
- writes into another subsystem's memory without an agreed interface;
- special cases for one feature or one scene inside generic code;
- interfaces shaped for a single caller;
- a change that touches modules its design note did not name.

## Debug tooling

Tools built to find a bug (checks, traces, switches, dumps) stay after the bug is found, behind a switch that costs nothing when off: an environment variable, and for shaders a define added only when the switch is on.
