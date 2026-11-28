# Module D: Data Interpretation (`dai_interpretation`)

Turns a caller-owned byte buffer into application-independent values, using
validated, configurable structure layouts. The module is pure computation: no
Windows API, no process access, no dependency on Modules A to C.

## Raw bytes vs. interpreted values

```
Module C  readBytes(address, size) ──► raw bytes (caller keeps them)
                                          │
Module D  interpretStruct(layout, bytes) ─┴─► StructValue (independent copy)
```

- **The raw buffer stays with the caller.** Interpretation takes a `ByteView`
  (pointer and size), never modifies it, and keeps no reference to it.
  `StructValue` / `Value` objects are self-contained copies.
- **The error code alone tells you which stage failed:**

  | Stage | Error codes |
  |---|---|
  | Reading (Module C) | `MemoryInaccessible`, `PartialRead`, `AccessDenied`, `ProcessTerminated` |
  | Interpreting (Module D) | `InvalidLayout`, `OutOfBounds`, `MalformedData` |

  Module D errors also name the field path, e.g.
  `PlayerRecord.position.y: value inf is not finite`.

## Dependencies

| Dependency | Kind | Notes |
|---|---|---|
| `dai_common` | header-only | `Result<T>`, `Error`; adds `InvalidLayout`, `OutOfBounds`, `MalformedData` |
| `dai_test_support` | tests only | `TestStructures.h` (documented structures), `TestHarness.h` |

## Public headers (`include/dai/interpretation/`)

| Header | Contents |
|---|---|
| `InterpretationTypes.h` | `ByteOrder`, `PrimitiveType`, `sizeOf`, `ByteView`, `ByteSpan` |
| `Primitive.h` | `decode<T>`, `decodeArray<T>`: bounds-checked primitive decoding in either byte order |
| `StructLayout.h` | `FieldDescriptor` + factories, `FieldConstraint`, `LayoutOptions`, `StructLayout::create` |
| `Interpreter.h` | `interpretStruct`, `interpretArray`, `InterpretOptions` |
| `Value.h` | `Value`, `NamedValue`, `StructValue` (`find`, `findPath`), `toString` |

## Defining a layout

```cpp
using namespace dai::interpretation;

auto vec3 = std::make_shared<const StructLayout>(StructLayout::create("Vec3", 12, 4, {
    scalarField("x", PrimitiveType::Float32, 0).finite(),
    scalarField("y", PrimitiveType::Float32, 4).finite(),
    scalarField("z", PrimitiveType::Float32, 8).finite(),
}).value());

auto player = StructLayout::create("PlayerRecord", 80, 8, {
    scalarField("magic",   PrimitiveType::UInt32, 0).oneOf({0x44414931}),
    scalarField("active",  PrimitiveType::Bool8,  7),
    structField("position", vec3, 16),
    scalarField("health",  PrimitiveType::Float64, 32).range(0, 100).finite(),
    arrayField ("inventory", PrimitiveType::Int32, 40, 4),
    stringField("name", 56, 16),
}, LayoutOptions{ByteOrder::Little, AlignmentPolicy::RequireNatural, /*requireZeroPadding*/ false});

auto value = interpretStruct(*player, rawBytes, InterpretOptions{sourceAddress});
if (value) { double hp = *value->findPath("health")->asFloat(); }
```

| Field factory | Meaning |
|---|---|
| `scalarField(name, type, offset)` | one primitive |
| `arrayField(name, type, offset, count)` | `count` primitives |
| `stringField(name, offset, length)` | NUL-terminated printable ASCII in `length` bytes |
| `bytesField(name, offset, length)` | opaque bytes |
| `structField(name, layout, offset, count = 1, stride = 0)` | nested structure(s) |

| Modifier | Effect (violations are `MalformedData`) |
|---|---|
| `.range(min, max)` | numeric value must be within [min, max] |
| `.finite()` | float must not be NaN or infinity |
| `.oneOf({...})` | integer must be one of the values (enums, magic numbers) |
| `.order(ByteOrder::Big)` | per-field byte-order override |
| `.unterminated()` | string may use all bytes without a NUL |

Always applied: `Bool8` must be 0 or 1, and strings must be printable ASCII up
to their NUL. If `LayoutOptions::requireZeroPadding` is set, padding bytes must
be 0. With `RequireNatural`, `InterpretOptions::sourceAddress` must be aligned.

## Validation performed by `StructLayout::create` (`InvalidLayout`)

- **Names:** empty, or duplicated.
- **Size and alignment:**
  - size 0;
  - alignment not a power of two;
  - size not a multiple of the alignment.
- **Fields:**
  - unknown kind or primitive type;
  - count 0;
  - missing nested layout;
  - a struct-array stride smaller than one element.
- **Bounds:** a field that extends past the structure size, including offsets
  that overflow.
- **Overlap:** two fields sharing bytes (unions are not supported).
- **Alignment (`RequireNatural` only):**
  - a field or stride not at its natural alignment;
  - a structure alignment smaller than one of its fields needs.
  - Packed formats use `AlignmentPolicy::AllowUnaligned`.
- **Constraints that don't fit the field type**, e.g. `.finite()` on an
  integer, or a range whose minimum is above its maximum.

`StructLayout::padding()` lists every byte no field covers, including tail
padding.

| Shared-interface role | Module D |
|---|---|
| Initialization / Configuration | `StructLayout::create`, `LayoutOptions`, `InterpretOptions` |
| Execution | `interpretStruct`, `interpretArray`, `decode<T>`, `decodeArray<T>` |
| Status / Error reporting | `Result<T>`, with the field path in the error context |
| Cleanup | none (stateless; nothing retained) |

## Behavior notes

- **Byte order is applied by the decoder.** Values are assembled from bytes in
  the requested order, so results don't depend on the host CPU. Source bytes
  may be unaligned.
- **Range checks compare as `double`.** Integers beyond 2^53 lose precision in
  the comparison. `oneOf` cannot match unsigned values above `INT64_MAX`.
- **Extra trailing bytes are ignored** by `interpretStruct`. Too few bytes is
  `OutOfBounds`.
- **No implicit conversions:** `Value` accessors return nothing on a kind
  mismatch. For example, `asSigned()` on an unsigned value returns nothing.
- **Deep equality.** `Value`, `NamedValue` and `StructValue` support `==`
  and `!=`, compared kind by kind and element by element. Signed 1 is not
  equal to Unsigned 1. Padding bytes are not part of a value. NaN never
  equals itself, so a NaN value always counts as changed. Module F's
  change-only publishing relies on this.

## Integration instructions

1. CMake: `add_subdirectory(modules/interpretation)` and
   `target_link_libraries(<target> PRIVATE dai::interpretation)`.
2. Without CMake: add the four `src/*.cpp` files and the
   `modules/interpretation/include` and `common/include` paths.
3. Pipeline with Module C:
   - Read with `reader.readBytes(address, layout.size())`.
   - On success, call `interpretStruct(layout, bytes, {address})`.
   - Keep `bytes` if you want to log the raw data next to the interpreted
     value or the error.
