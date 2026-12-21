# Math

A pure battery. Use `import Math` for scalar functions, constants, random
streams, Vector4, Quaternion, Matrix, geometry and easing. Native float3
`Vector` construction and operations remain in stdlib. Angles are in radians;
advanced types store doubles and round to floats when producing a native vector.

`clamped` rejects a lower bound greater than the upper bound (`@requires(lo <= hi)`) and retains ordinary
floating-point NaN behavior. Scalar `lerp` returns the exact second endpoint
when `t == 1`. `map` uses its scalar formula even for a zero-width source range,
so NaN or infinity can result. Scalar functions do not dispatch to Int or vector
operations: use native `Vector` operations or the advanced type's own methods
for those domains. Exponentiation uses `^`.

## Effects and purity

`Math` exports `effect Random` for operations that read or mutate the module-wide
default PRNG (`Math.random`, `Math.seedRandom`, `Math.shuffle`, `Math.shuffled`,
`Math.randomElement`). Pure scalar functions, `Vector4`, `Quaternion`, `Matrix`
arithmetic, geometry queries, and `Easing` curves are annotated `@pure @bounded`.
Isolated `Math.RandomGenerator` instances mutate only themselves and do not carry
`Random`, so deterministic simulation loops can enforce `@forbid(Random)` while
using an explicit seeded generator.

## Embedding

Link `libtork_math.a` and call `tork_open_math(L)` to register its loader.
Registration creates no module or global. Imports use the existing per-state
module registry and return the same canonical module. There is no global
Math opener; stdlib never opens or links Math. Embedded bytecode needs no compiler.
`TORK_NO_LIB_MATH` disables loading the battery and reports an error on import.

Math uses ordinary calls, including first-class functions and calls through
shadowed or reassigned bindings. Former Math builtin entries are removed completely; embedded bytecode is rebuilt.
Numeric contracts, PCG32 and xoshiro256** algorithms and seeded sequences stay
the same (both are non-cryptographic PRNGs). The default stream lives in
registry-owned userdata, created on first import without platform calls and
seeded without exposing raw heap pointers. Repeated registration/import never
reseeds it. Failed loading publishes no module and can be retried.

Vector4, Quaternion and Matrix reserve `TORK_MATH_UTAG`, +1 and +2 for the
state's lifetime (default 100, configured consistently for the battery and
host). Hosts must leave those tags and their callbacks/getters unused. Public
metatable/destructor checks reject conflicting ownership. Battery-owned
metatables survive a failed import so that loading can retry. The battery uses
only public C APIs and hosts must honor the reserved tag range.

## Vectors

Use the callable standard `Vector(x, y, z)` namespace and its static
operations. The VM's native representation is float3 and z defaults to zero.
`Vector.zero`, `Vector.one` and x/y/z axis constants are the sole copies.
There are no `Vector2`, `Vector3` or native-vector method aliases.

## `Math.Vector4`

| Member | Result |
|---|---|
| `Math.Vector4(x, y, z, w)`, `Math.Vector4(v, w)` | from four numbers, or a vector and `w` |
| `Math.Vector4.zero`, `.one` | |
| `p.x`, `p.y`, `p.z`, `p.w` | the components (read only) |
| `+`, `-` (a `Vector4`), `*`, `/` (a `Vector4` or a number, either side for `*`), unary `-`, `==` | new values |
| `dot(q)`, `magnitude()`, `magnitudeSquared()`, `normalized()`, `lerp(to, t)` | |
| `xyz()` | the vector of the first three components |
| `String(v)` | `Vector4(1, 2, 3, 4)` |

## `Math.Quaternion`

| Member | Result |
|---|---|
| `Math.Quaternion(x, y, z, w)` | from its components |
| `Math.Quaternion(axis, angle)` | the rotation by `angle` around the vector `axis` (normalized first) |
| `Math.Quaternion.identity` | |
| `Math.Quaternion.between(from, to)` | the shortest rotation taking the direction `from` to `to` |
| `q.x`, `q.y`, `q.z`, `q.w` | the components (read only) |
| `q * r` | the composition: `r`'s rotation, then `q`'s |
| `q * v` | the vector `v` rotated |
| `conjugate()`, `inverse()`, `normalized()`, `magnitude()`, `dot(r)` | |
| `slerp(to, t)` | spherical interpolation along the shorter arc |
| `angle()`, `axis()` | the rotation's angle and unit axis (the x axis for the identity) |
| `==`, `String(q)` | `Quaternion(0, 0, 0, 1)` |

## `Math.Matrix`

A 4×4 matrix in column-major order, for column vectors (`m * v`).

| Member | Result |
|---|---|
| `Math.Matrix()`, `Math.Matrix.identity` | an identity matrix (`Math.Matrix.identity` is a constant) |
| `Math.Matrix(t)` | from a table of 16 numbers, column by column |
| `Math.Matrix.translation(v)`, `Math.Matrix.scale(s)` | `s` is a vector or a number |
| `Math.Matrix.rotation(q)`, `Math.Matrix.rotation(axis, angle)` | from a `Quaternion`, or an axis and an angle |
| `Math.Matrix.perspective(fovy, aspect, near, far)` | right-handed, clip depth `-1..1` |
| `Math.Matrix.orthographic(left, right, bottom, top, near, far)` | the same conventions |
| `Math.Matrix.lookAt(eye, target, up)` | a view matrix looking down `-z` |
| `m.element(row, column)` | 1-based |
| `m * n` | the product; `m * p` for a `Vector4` gives a `Vector4` |
| `m.transform(point)` | the vector `point` with w = 1, divided by the result's w when that is not 0 or 1 |
| `m.transformDirection(v)` | the vector `v` with w = 0 |
| `transposed()`, `determinant()` | |
| `inverse()` | the inverse, or nil when the matrix is singular |
| `toArray()` | the 16 numbers, column by column |
| `==`, `String(m)` | four rows, `Matrix([1, 0, 0, 0], ...)` |

`String` descriptions are for display. In particular, Matrix prints four
rows; that text is not a flat-table initializer that can be pasted back.
Non-finite components and host-defined descriptions are also display-only.

## Interpolation, easing and geometry

| Function | Result |
|---|---|
| `Math.lerp(a, b, t)` | the core scalar interpolation, with exact t=1 endpoint handling |
| `Math.inverseLerp(a, b, v)` | the `t` of `v` between the numbers `a` and `b` (0 when equal) |
| `Math.map(v, fromLow, fromHigh, toLow, toHigh)` | the core scalar map, including its zero-width behavior |
| `Math.clamped(x, lo, hi)`, `Math.smoothstep(edge0, edge1, x)` | numbers |
| `Math.radians(degrees)`, `Math.degrees(radians)` | |
| `Math.bezier(p0, p1, p2, p3, t)`, `Math.catmullRom(p0, p1, p2, p3, t)` | cubic curves through numbers or vectors |
| `Math.Easing.linear(t)` and `Math.Easing.<in, out, inOut><Quad, Cubic, Quart, Quint, Sine, Expo, Circ, Back, Elastic, Bounce>(t)` | the usual easing curves on `0..1`, as `Math.Easing.inOutCubic(t)` |
| `Math.rayPlane(origin, direction, point, normal)` | the distance `t >= 0` along the ray (in units of `direction`) where it meets the plane, or nil |
| `Math.raySphere(origin, direction, center, radius)` | the nearest `t >= 0`, or nil |
| `Math.rayBox(origin, direction, min, max)` | the nearest `t >= 0` for the axis-aligned box, or nil |
| `Math.rayTriangle(origin, direction, a, b, c)` | the `t >= 0` where the ray meets the triangle, or nil |
| `Math.closestPointOnSegment(p, a, b)` | a vector |

Native vector interpolation is `Vector.lerp`; four-component interpolation is
`p.lerp(to, t)` on a Vector4. `Math.Quaternion.rotate` is removed; `Math.infinity`
replaces `Math.huge`, and `Math.Matrix.identity` provides a constant identity matrix.

The checker exposes these constructors only under `Math`; the native protocol
declarations used by its definition file are type metadata, not extra runtime
global constructors. Qualified imported namespace types such as
`Math.Quaternion` resolve through the same declared types as their constructors.

## Random streams

`Math.random` and `Math.seedRandom` retain the existing per-state PCG32
algorithm, argument limits and seed conversion. That stream is also the
default for `Math.shuffle`, `Math.shuffled`, `Math.randomElement` and Foundation UUIDs.
Importing Foundation creates no second generator and does not reseed Math.

`Math.RandomGenerator(seed)` explicitly constructs an independent xoshiro256**
userdata containing the existing four 64-bit state words. Its SplitMix seeding
uses the seed Double's bit pattern, as before, including the distinction
between positive and negative zero. Reproducibility is per algorithm, seed
bit pattern and operation sequence; PCG and xoshiro seeds are not interchangeable.
There is no automatically allocated isolated generator or Foundation re-export.

- `g.wholeNumber(lo, hi) -> Double` returns a whole-valued Double in the
  inclusive interval. Bounds must be finite integral Doubles in
  `[-2^63, 2^63)`, ordered, with `hi - lo < 2^53`. Validation precedes native
  conversion; invalid bounds raise an argument error. It does not return Int.
- `g.double(lo = 0, hi = 1) -> Double` retains the existing 53-bit uniform
  draw and interpolation `lo + u * (hi - lo)`, with `0 <= u < 1`.
  Ordered finite endpoints with a finite span give the intended range;
  floating rounding can reach an endpoint. Nonfinite/reversed endpoints
  retain floating arithmetic behavior; this method performs no integer cast.
- `g.bool() -> Bool` consumes one draw and returns its high bit.

Collection operations accept an optional generator, for example
`Math.shuffle(items, g)` or `Math.randomElement(items, g)`. There are no
`g.shuffle`, `g.element`, `g.int` or `seeded` aliases.

## Collection randomness

These operations belong to Math and require `import Math`.

`Math.shuffle(table, generator?)` mutates the contiguous 1-based sequence and
returns no value. `Math.shuffled(table, generator?)` returns a fresh array containing
only that sequence, with no metatable or unrelated hash entries.
`Math.randomElement(table, generator?)` returns one sequence element, or nil if the
sequence is empty. The sequence ends at its first nil. Empty selection and
sequences shorter than two for shuffle consume no random draws. Mutation
respects readonly tables.

The generator is optional: omitted or nil uses the state-wide Math PCG32
stream; an explicit `Math.RandomGenerator` uses its independent xoshiro
stream. Default draws use the existing `Math.random(n)` integer mapping and
its positive C-int interval limit. A disabled Math battery rejects imports. Isolated generator construction and bounds are documented in
[Random streams](#random-streams).

## Reference

<!-- tork doc begin -->

### Math.Easing

```swift
let Easing: [String: Any]
```

Easing curves on `0...1`: `linear`, and for each of Quad, Cubic, Quart,
Quint, Sine, Expo, Circ, Back, Elastic and Bounce an `in`, `out` and
`inOut` form, such as `Math.Easing.inOutCubic(t)`.

```swift
import Math
print(Math.Easing.linear(0.25), Math.round(Math.Easing.inOutCubic(1)))   // 0.25 1
```

### Math.inverseLerp

```swift
@pure
```

Returns the position of a number between two others: the `t` for which `lerp(a, b, t)` is `v`.

**Parameters**

- `a`: The value at 0.
- `b`: The value at 1.
- `v`: The number.

**Returns:** `t`, or 0 when `a` equals `b`.

```swift
import Math
print(Math.inverseLerp(10, 20, 15))   // 0.5
```

### Math.smoothstep

```swift
@pure
```

Returns a smooth step from 0 to 1 between two edges, `3t² - 2t³` of the clamped position.

**Parameters**

- `e0`: The edge where it is 0.
- `e1`: The edge where it is 1.
- `x`: The number.

**Returns:** The value, from 0 through 1.

```swift
import Math
print(Math.smoothstep(0, 1, 0.5))   // 0.5
```

### Math.bezier

```swift
func bezier(_ p0: Any, _ p1: Any, _ p2: Any, _ p3: Any, _ t: Double) -> Any
```

Evaluates a cubic Bézier curve through numbers or vectors.

**Parameters**

- `p0`: The start.
- `p1`: The first control point.
- `p2`: The second control point.
- `p3`: The end.
- `t`: The position, from 0 through 1.

**Returns:** The point.

```swift
import Math
print(Math.bezier(0, 0, 1, 1, 0.5))   // 0.5
```

### Math.catmullRom

```swift
func catmullRom(_ p0: Any, _ p1: Any, _ p2: Any, _ p3: Any, _ t: Double) -> Any
```

Evaluates a Catmull-Rom spline segment, which passes through `p1` and `p2`.

**Parameters**

- `p0`: The point before.
- `p1`: The segment's start.
- `p2`: The segment's end.
- `p3`: The point after.
- `t`: The position, from 0 through 1.

**Returns:** The point.

```swift
import Math
print(Math.catmullRom(0, 1, 2, 3, 0))   // 1
```

### RandomGenerator.init

```swift
@pure
```

Constructs an independent xoshiro stream from the seed Double's bits.

**Parameters**

- `seed`: The seed.

### RandomGenerator.wholeNumber

```swift
@bounded
```

Returns a whole-valued Double in the inclusive interval.

Bounds must be finite integral Doubles in [-2^63, 2^63), ordered,
with a difference below 2^53. Invalid bounds raise an argument error.

**Parameters**

- `lo`: The lowest value.
- `hi`: The highest value.

**Returns:** The whole number, as a Double.

```swift
import Math
let g = Math.RandomGenerator(42)
print(type(of: g.wholeNumber(1, 1)))   // number
```

### RandomGenerator.double

```swift
@bounded
```

Returns the existing 53-bit uniform draw interpolated between bounds.

**Parameters**

- `lo`: The lower endpoint, default zero.
- `hi`: The upper endpoint, default one.

**Returns:** lo + u * (hi - lo), where 0 <= u < 1; rounding and
  nonfinite/reversed endpoints retain ordinary floating arithmetic.

```swift
import Math
let g = Math.RandomGenerator(42)
let x = g.double()
print(x >= 0 && x < 1)   // true
```

### RandomGenerator.bool

```swift
@bounded
```

Returns a random boolean from the high bit of one draw.

**Returns:** The boolean.

```swift
import Math
print(type(of: Math.RandomGenerator(42).bool()))   // boolean
```

### Vector4.init

```swift
@pure
```

Creates a four-component vector, from four numbers or from a vector and `w`.

**Parameters**

- `x`: The first component, or a vector of the first three.
- `y`: The second component, or `w` after a vector.
- `z`: The third component.
- `w`: The fourth component.

```swift
import Math
print(Math.Vector4(1, 2, 3, 4), Math.Vector4(Vector(1, 2, 3), 4))   // Vector4(1, 2, 3, 4) Vector4(1, 2, 3, 4)
```

### Vector4.zero

```swift
static let zero: Vector4
```

The vector (0, 0, 0, 0).

```swift
import Math
print(Math.Vector4.zero)   // Vector4(0, 0, 0, 0)
```

### Vector4.one

```swift
static let one: Vector4
```

The vector (1, 1, 1, 1).

```swift
import Math
print(Math.Vector4.one)   // Vector4(1, 1, 1, 1)
```

### Vector4.x

```swift
let x: Double
```

The x component, read only.

```swift
import Math
print(Math.Vector4(1, 2, 3, 4).x)   // 1
```

### Vector4.y

```swift
let y: Double
```

The y component, read only.

```swift
import Math
print(Math.Vector4(1, 2, 3, 4).y)   // 2
```

### Vector4.z

```swift
let z: Double
```

The z component, read only.

```swift
import Math
print(Math.Vector4(1, 2, 3, 4).z)   // 3
```

### Vector4.w

```swift
let w: Double
```

The w component, read only.

```swift
import Math
print(Math.Vector4(1, 2, 3, 4).w)   // 4
```

### Vector4.dot

```swift
@pure
```

Returns the dot product with another `Vector4`.

**Parameters**

- `q`: The other vector.

**Returns:** The dot product.

```swift
import Math
print(Math.Vector4.one.dot(Math.Vector4(1, 2, 3, 4)))   // 10
```

### Vector4.magnitude

```swift
@pure
```

Returns the vector's length.

**Returns:** The magnitude.

```swift
import Math
print(Math.Vector4(2, 0, 0, 0).magnitude())   // 2
```

### Vector4.magnitudeSquared

```swift
@pure
```

Returns the square of the vector's length.

**Returns:** The squared magnitude.

```swift
import Math
print(Math.Vector4(1, 1, 1, 1).magnitudeSquared())   // 4
```

### Vector4.normalized

```swift
@pure
```

Returns the unit vector of the same direction; the zero vector stays zero.

**Returns:** The unit vector.

```swift
import Math
print(Math.Vector4(0, 0, 0, 3).normalized())   // Vector4(0, 0, 0, 1)
```

### Vector4.lerp

```swift
@pure
```

Interpolates linearly to another `Vector4`.

**Parameters**

- `to`: The vector at `t` 1.
- `t`: The position.

**Returns:** The interpolated vector.

```swift
import Math
print(Math.Vector4.zero.lerp(Math.Vector4(2, 2, 2, 2), 0.5))   // Vector4(1, 1, 1, 1)
```

### Vector4.xyz

```swift
@pure
```

Returns the native vector of the first three components.

**Returns:** The vector.

```swift
import Math
print(Math.Vector4(1, 2, 3, 4).xyz())   // 1, 2, 3
```

### Vector4.+

```swift
@pure
```

Adds two `Vector4`s component-wise.

```swift
import Math
print(Math.Vector4.one + Math.Vector4.one)   // Vector4(2, 2, 2, 2)
```

### Vector4.-

```swift
@pure
```

Subtracts two `Vector4`s component-wise.

```swift
import Math
print(Math.Vector4.one - Math.Vector4.one)   // Vector4(0, 0, 0, 0)
```

### Vector4.*

```swift
@pure
```

Multiplies component-wise by a `Vector4` or a number, on either side.

```swift
import Math
print(Math.Vector4.one * 3)   // Vector4(3, 3, 3, 3)
```

### Vector4./

```swift
@pure
```

Divides component-wise by a `Vector4` or a number.

```swift
import Math
print(Math.Vector4(2, 4, 6, 8) / 2)   // Vector4(1, 2, 3, 4)
```

### Vector4.-

```swift
@pure
```

Negates every component.

```swift
import Math
print(-Math.Vector4.one)   // Vector4(-1, -1, -1, -1)
```

### Quaternion.init

```swift
@pure
```

Creates a quaternion from its components, or the rotation by an angle around an axis.

**Parameters**

- `x`: The x component, or the rotation's axis (normalized first).
- `y`: The y component, or the angle in radians after an axis.
- `z`: The z component.
- `w`: The w component.

```swift
import Math
print(Math.Quaternion(Vector.zAxis, 0))   // Quaternion(0, 0, 0, 1)
```

### Quaternion.identity

```swift
static let identity: Quaternion
```

The rotation by nothing, (0, 0, 0, 1).

```swift
import Math
print(Math.Quaternion.identity)   // Quaternion(0, 0, 0, 1)
```

### Quaternion.between

```swift
@pure
```

Returns the shortest rotation taking one direction to another.

**Parameters**

- `from`: The first direction.
- `to`: The second direction.

**Returns:** The rotation.

```swift
import Math
let q = Math.Quaternion.between(Vector.xAxis, Vector.yAxis)
print((q * Vector.xAxis).y > 0.999)   // true
```

### Quaternion.x

```swift
let x: Double
```

The x component, read only.

```swift
import Math
print(Math.Quaternion.identity.x)   // 0
```

### Quaternion.y

```swift
let y: Double
```

The y component, read only.

```swift
import Math
print(Math.Quaternion.identity.y)   // 0
```

### Quaternion.z

```swift
let z: Double
```

The z component, read only.

```swift
import Math
print(Math.Quaternion.identity.z)   // 0
```

### Quaternion.w

```swift
let w: Double
```

The w component, read only.

```swift
import Math
print(Math.Quaternion.identity.w)   // 1
```

### Quaternion.conjugate

```swift
@pure
```

Returns the conjugate, the same rotation reversed for a unit quaternion.

**Returns:** (-x, -y, -z, w).

```swift
import Math
print(Math.Quaternion(1, 2, 3, 4).conjugate())   // Quaternion(-1, -2, -3, 4)
```

### Quaternion.inverse

```swift
@pure
```

Returns the inverse, which undoes the rotation.

**Returns:** The inverse.

```swift
import Math
print(Math.Quaternion.identity.inverse())   // Quaternion(-0, -0, -0, 1)
```

### Quaternion.normalized

```swift
@pure
```

Returns the quaternion scaled to length 1.

**Returns:** The unit quaternion.

```swift
import Math
print(Math.Quaternion(0, 0, 0, 2).normalized())   // Quaternion(0, 0, 0, 1)
```

### Quaternion.magnitude

```swift
@pure
```

Returns the quaternion's magnitude.

**Returns:** The magnitude.

```swift
import Math
print(Math.Quaternion(0, 0, 0, 2).magnitude())   // 2
```

### Quaternion.dot

```swift
@pure
```

Returns the dot product with another quaternion.

**Parameters**

- `r`: The other quaternion.

**Returns:** The dot product.

```swift
import Math
print(Math.Quaternion.identity.dot(Math.Quaternion.identity))   // 1
```

### Quaternion.slerp

```swift
@pure
```

Interpolates spherically to another rotation, along the shorter arc.

**Parameters**

- `to`: The rotation at `t` 1.
- `t`: The position.

**Returns:** The interpolated rotation.

```swift
import Math
print(Math.Quaternion.identity.slerp(Math.Quaternion.identity, 0.5))   // Quaternion(0, 0, 0, 1)
```

### Quaternion.angle

```swift
@pure
```

Returns the rotation's angle, in radians.

**Returns:** The angle.

```swift
import Math
print(Math.Quaternion(Vector.zAxis, Math.pi).angle() == Math.pi)   // true
```

### Quaternion.axis

```swift
@pure
```

Returns the rotation's unit axis; the x axis for the identity.

**Returns:** The axis.

```swift
import Math
print(Math.Quaternion.identity.axis())   // 1, 0, 0
```

### Quaternion.*

```swift
@pure
```

Composes two rotations: `q * r` is `r`'s rotation, then `q`'s.

```swift
import Math
print(Math.Quaternion.identity * Math.Quaternion.identity)   // Quaternion(0, 0, 0, 1)
```

### Quaternion.*

```swift
@pure
```

Rotates a vector, as `q * v`.

```swift
import Math
print(Math.Quaternion.identity * Vector(1, 2, 3))   // 1, 2, 3
```

### Matrix.init

```swift
@pure
```

Creates a 4×4 matrix from 16 numbers, column by column, or the identity.

**Parameters**

- `t`: The numbers; the identity when omitted.

```swift
import Math
print(Math.Matrix().element(1, 1))   // 1
```

### Matrix.identity

```swift
static let identity: Matrix
```

The 4×4 identity matrix.

```swift
import Math
print(Math.Matrix.identity.determinant())   // 1
```

### Matrix.translation

```swift
@pure
```

Returns the matrix that moves points by a vector.

**Parameters**

- `v`: The offset.

**Returns:** The matrix.

```swift
import Math
print(Math.Matrix.translation(Vector(1, 2, 3)).transform(Vector.zero))   // 1, 2, 3
```

### Matrix.scale

```swift
@pure
```

Returns the matrix that scales by a vector or a number.

**Parameters**

- `s`: The scale, per axis or for all.

**Returns:** The matrix.

```swift
import Math
print(Math.Matrix.scale(2).transform(Vector.one))   // 2, 2, 2
```

### Matrix.rotation

```swift
@pure
```

Returns a rotation matrix, from a `Quaternion` or from an axis and an angle.

**Parameters**

- `q`: The quaternion, or the axis.
- `angle`: The angle in radians after an axis.

**Returns:** The matrix.

```swift
import Math
print(Math.Matrix.rotation(Math.Quaternion.identity).determinant())   // 1
```

### Matrix.perspective

```swift
@pure
```

Returns a right-handed perspective projection, with clip depth -1 through 1.

**Parameters**

- `fovy`: The vertical field of view, in radians.
- `aspect`: Width over height.
- `near`: The near plane's distance.
- `far`: The far plane's distance.

**Returns:** The matrix.

```swift
import Math
print(Math.round(Math.Matrix.perspective(Math.pi / 2, 1, 1, 10).element(1, 1)))   // 1
```

### Matrix.orthographic

```swift
@pure
```

Returns an orthographic projection, with the same conventions as `perspective`.

**Parameters**

- `left`: The left plane.
- `right`: The right plane.
- `bottom`: The bottom plane.
- `top`: The top plane.
- `near`: The near plane.
- `far`: The far plane.

**Returns:** The matrix.

```swift
import Math
print(Math.Matrix.orthographic(-1, 1, -1, 1, -1, 1).element(1, 1))   // 1
```

### Matrix.lookAt

```swift
@pure
```

Returns a view matrix at a point, looking at a target down -z.

**Parameters**

- `eye`: The viewer's position.
- `target`: The point looked at.
- `up`: The up direction.

**Returns:** The matrix.

```swift
import Math
let m = Math.Matrix.lookAt(Vector(0, 0, 5), Vector.zero, Vector.yAxis)
print(m.transform(Vector.zero))   // 0, 0, -5
```

### Matrix.element

```swift
@pure
```

Returns one element, 1-based.

**Parameters**

- `row`: The row, from 1 through 4.
- `column`: The column, from 1 through 4.

**Returns:** The element.

```swift
import Math
print(Math.Matrix().element(2, 2), Math.Matrix().element(1, 2))   // 1 0
```

### Matrix.transform

```swift
@pure
```

Returns a point transformed, with w = 1, divided by the result's w when that is not 0 or 1.

**Parameters**

- `point`: The point.

**Returns:** The transformed point.

```swift
import Math
print(Math.Matrix.translation(Vector.xAxis).transform(Vector.zero))   // 1, 0, 0
```

### Matrix.transformDirection

```swift
@pure
```

Returns a direction transformed, with w = 0, so translation does not apply.

**Parameters**

- `v`: The direction.

**Returns:** The transformed direction.

```swift
import Math
print(Math.Matrix.translation(Vector.xAxis).transformDirection(Vector.yAxis))   // 0, 1, 0
```

### Matrix.transposed

```swift
@pure
```

Returns the transposed matrix.

**Returns:** The transpose.

```swift
import Math
print(Math.Matrix.translation(Vector.xAxis).transposed().element(4, 1))   // 1
```

### Matrix.determinant

```swift
@pure
```

Returns the matrix's determinant.

**Returns:** The determinant.

```swift
import Math
print(Math.Matrix.scale(2).determinant())   // 8
```

### Matrix.inverse

```swift
@pure
```

Returns the inverse matrix.

**Returns:** The inverse, or nil when the matrix is singular.

```swift
import Math
print(Math.Matrix.scale(0).inverse())   // nil
```

### Matrix.toArray

```swift
@pure
```

Returns the 16 numbers, column by column.

**Returns:** The array.

```swift
import Math
print(#Math.Matrix().toArray())   // 16
```

### Matrix.*

```swift
@pure
```

Multiplies two matrices.

```swift
import Math
print((Math.Matrix.scale(2) * Math.Matrix.scale(3)).determinant())   // 216
```

### Matrix.*

```swift
@pure
```

Transforms a `Vector4`.

```swift
import Math
print(Math.Matrix() * Math.Vector4.one)   // Vector4(1, 1, 1, 1)
```

### abs

```swift
@pure
```

Returns the absolute value of a number.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.abs(-3))   // 3
```

### acos

```swift
@pure
```

Returns the arc cosine of a number, in radians.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.acos(1))   // 0
```

### asin

```swift
@pure
```

Returns the arc sine of a number, in radians.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.asin(0))   // 0
```

### atan

```swift
@pure
```

Returns the arc tangent of a number, in radians.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.atan(0))   // 0
```

### atan2

```swift
@pure
```

Returns the angle of the point (x, y), in radians, using both signs for the quadrant.

**Parameters**

- `y`: The y coordinate.
- `x`: The x coordinate.

**Returns:** The angle, from -π through π.

```swift
import Math
print(Math.atan2(0, -1) == Math.pi)   // true
```

### cbrt

```swift
@pure
```

Returns the cube root of a number.

**Parameters**

- `x`: The number.

**Returns:** The cube root.

```swift
import Math
print(Math.cbrt(8))   // 2
```

### ceil

```swift
@pure
```

Returns the smallest whole number not less than a number.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.ceil(1.2), Math.ceil(-1.2))   // 2 -1
```

### clamped

```swift
@pure
```

Returns a number limited to a range.

**Parameters**

- `x`: The number.
- `min`: The lower bound.
- `max`: The upper bound, not less than `min`.

**Returns:** `min` when `x` is below it, `max` when above, and `x` otherwise.
**Throws:** An error when `max` is less than `min`.

```swift
import Math
print(Math.clamped(5, 0, 3))   // 3
```

### cos

```swift
@pure
```

Returns the cosine of an angle in radians.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.cos(0))   // 1
```

### cosh

```swift
@pure
```

Returns the hyperbolic cosine of a number.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.cosh(0))   // 1
```

### degrees

```swift
@pure
```

Converts an angle from radians to degrees.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.degrees(Math.pi))   // 180
```

### e

```swift
let e: Double
```

Euler's number, the base of natural logarithms.

```swift
import Math
print(Math.e > 2.71 && Math.e < 2.72)   // true
```

### exp

```swift
@pure
```

Returns e raised to a power.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.exp(0))   // 1
```

### floor

```swift
@pure
```

Returns the largest whole number not greater than a number.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.floor(1.8), Math.floor(-1.2))   // 1 -2
```

### fractionAndExponent

```swift
@pure
```

Splits a number into a fraction and a power of two: x = m * 2^e.

**Parameters**

- `x`: The number.

**Returns:** `m`, with an absolute value from 0.5 up to 1 (0 for 0), and `e`.

```swift
import Math
print(Math.fractionAndExponent(8))   // 0.5 4
```

### hypot

```swift
@pure
```

Returns the Euclidean hypotenuse `sqrt(x*x + y*y)` without undue overflow.

**Parameters**

- `x`: First leg.
- `y`: Second leg.

**Returns:** The hypotenuse.

```swift
import Math
print(Math.hypot(3, 4))   // 5
```

### infinity

```swift
let infinity: Double
```

Positive infinity.

```swift
import Math
print(Math.infinity > 1e308)   // true
```

### integerAndFraction

```swift
@pure
```

Splits a number into its whole part and its fraction.

**Parameters**

- `x`: The number.

**Returns:** The whole part, toward zero, and the rest, with the sign of `x`.

```swift
import Math
print(Math.integerAndFraction(3.25))   // 3 0.25
```

### isApproximatelyEqual

```swift
@pure
```

Returns whether two numbers are within `tolerance` of each other (default `1e-9`).

**Parameters**

- `a`: First number.
- `b`: Second number.
- `tolerance`: Maximum allowed difference; `1e-9` when omitted.

**Returns:** Whether `abs(a - b) <= tolerance`.

```swift
import Math
print(Math.isApproximatelyEqual(0.1 + 0.2, 0.3))   // true
```

### isFinite

```swift
@pure
```

Returns whether a number is neither infinite nor NaN.

**Parameters**

- `x`: The number.

**Returns:** Whether it is finite.

```swift
import Math
print(Math.isFinite(1), Math.isFinite(Math.infinity))   // true false
```

### isInfinite

```swift
@pure
```

Returns whether a number is an infinity.

**Parameters**

- `x`: The number.

**Returns:** Whether it is infinite.

```swift
import Math
print(Math.isInfinite(-Math.infinity))   // true
```

### isNaN

```swift
@pure
```

Returns whether a number is NaN.

**Parameters**

- `x`: The number.

**Returns:** Whether it is NaN.

```swift
import Math
print(Math.isNaN(0 / 0), Math.isNaN(1))   // true false
```

### lerp

```swift
@pure
```

Interpolates linearly between two numbers.

**Parameters**

- `a`: The value at `t` 0.
- `b`: The value at `t` 1, returned exactly there.
- `t`: The position.

**Returns:** `a + (b - a) * t`.

```swift
import Math
print(Math.lerp(10, 20, 0.25))   // 12.5
```

### log

```swift
@pure
```

Returns the logarithm of a number.

**Parameters**

- `x`: The number.
- `base`: The base; e when omitted.

**Returns:** The logarithm.

```swift
import Math
print(Math.log(8, 2), Math.log(1))   // 3 0
```

### log10

```swift
@pure
```

Returns the base-10 logarithm of a number.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.log10(1000))   // 3
```

### log2

```swift
@pure
```

Returns the base-2 logarithm of a number.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.log2(8))   // 3
```

### map

```swift
@pure
```

Maps a number from one range to another, linearly.

**Parameters**

- `x`: The number.
- `inMin`: The start of its range.
- `inMax`: The end of its range.
- `outMin`: The start of the target range.
- `outMax`: The end of the target range.

**Returns:** The number at the same position in the target range.

```swift
import Math
print(Math.map(5, 0, 10, 0, 100))   // 50
```

### max

```swift
@pure
```

Returns the largest of its arguments.

**Parameters**

- `values`: One or more numbers.

**Returns:** The largest.

```swift
import Math
print(Math.max(3, 7, 5))   // 7
```

### min

```swift
@pure
```

Returns the smallest of its arguments.

**Parameters**

- `values`: One or more numbers.

**Returns:** The smallest.

```swift
import Math
print(Math.min(3, 7, 5))   // 3
```

### nan

```swift
let nan: Double
```

A NaN, the number that is not equal to itself.

```swift
import Math
print(Math.nan == Math.nan)   // false
```

### noise

```swift
@pure
```

Returns Perlin noise at a point in one, two or three dimensions.

**Parameters**

- `x`: The first coordinate.
- `y`: The second coordinate; 0 when omitted.
- `z`: The third coordinate; 0 when omitted.

**Returns:** A value from about -1 through 1, 0 at whole coordinates.

```swift
import Math
print(Math.noise(1, 2, 3))   // 0
```

### phi

```swift
let phi: Double
```

The golden ratio, (1 + √5) / 2.

```swift
import Math
print(Math.floor(Math.phi * 1000))   // 1618
```

### pi

```swift
let pi: Double
```

The ratio of a circle's circumference to its diameter.

```swift
import Math
print(Math.floor(Math.pi * 100))   // 314
```

### radians

```swift
@pure
```

Converts an angle from degrees to radians.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.radians(180) == Math.pi)   // true
```

### random

```swift
@bounded
```

Returns a pseudo-random number.

With no argument it is a number from 0 up to 1; `Math.random(upTo: n)` is a
whole number from 1 through `n`; `Math.random(from: a, to: b)` is a whole
number from `a` through `b`.

**Parameters**

- `lower`: The lowest whole number, or the highest when it is the only one.
- `upper`: The highest whole number.

**Returns:** The number.

```swift
import Math
let r = Math.random(from: 1, to: 6)
print(r >= 1 && r <= 6)   // true
```

### round

```swift
@pure
```

Returns the nearest whole number, halves away from zero.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.round(2.5), Math.round(-2.5))   // 3 -3
```

### scale

```swift
@pure
```

Returns a number times a power of two, written `Math.scale(m, byPowerOfTwo: e)`.

**Parameters**

- `m`: The number.
- `exponent`: The power of two.

**Returns:** `m * 2^exponent`.

```swift
import Math
print(Math.scale(0.5, byPowerOfTwo: 4))   // 8
```

### seedRandom

```swift
@bounded
```

Seeds `Math.random`'s generator, so the same seed gives the same numbers.

**Parameters**

- `seed`: The seed.

```swift
import Math
Math.seedRandom(7)
let a = Math.random()
Math.seedRandom(7)
print(Math.random() == a)   // true
```

### sign

```swift
@pure
```

Returns the sign of a number.

**Parameters**

- `x`: The number.

**Returns:** -1, 0 or 1.

```swift
import Math
print(Math.sign(-3), Math.sign(0), Math.sign(2))   // -1 0 1
```

### sin

```swift
@pure
```

Returns the sine of an angle in radians.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.sin(0))   // 0
```

### sinh

```swift
@pure
```

Returns the hyperbolic sine of a number.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.sinh(0))   // 0
```

### sqrt

```swift
@pure
```

Returns the square root of a number.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.sqrt(16))   // 4
```

### sqrt2

```swift
let sqrt2: Double
```

The square root of 2.

```swift
import Math
print(Math.floor(Math.sqrt2 * 1000))   // 1414
```

### tan

```swift
@pure
```

Returns the tangent of an angle in radians.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.tan(0))   // 0
```

### tanh

```swift
@pure
```

Returns the hyperbolic tangent of a number.

**Parameters**

- `x`: The number.

**Returns:** The result.

```swift
import Math
print(Math.tanh(0))   // 0
```

### tau

```swift
let tau: Double
```

The ratio of a circle's circumference to its radius, 2π.

```swift
import Math
print(Math.tau == 2 * Math.pi)   // true
```

### trunc

```swift
@pure
```

Returns the integer part of a number by rounding toward zero.

**Parameters**

- `x`: The number.

**Returns:** The truncated number.

```swift
import Math
print(Math.trunc(3.9), Math.trunc(-3.9))   // 3 -3
```

### truncatingRemainder

```swift
@pure
```

Returns the remainder of a division truncated toward zero, with the dividend's sign.

`%` is the floored remainder, with the divisor's sign.

**Parameters**

- `x`: The dividend.
- `y`: The divisor.

**Returns:** `x - y * trunc(x / y)`.

```swift
import Math
print(Math.truncatingRemainder(-7, 2), -7 % 2)   // -1 1
```

### inverseLerp

```swift
@pure
```

Returns the interpolation position, or zero for equal endpoints.

**Returns:** The result.

### smoothstep

```swift
@pure
```

Returns a cubic smooth step between two edges.

**Returns:** The result.

### bezier

```swift
@pure
```

Evaluates a cubic Bézier curve through numbers or vectors.

**Returns:** The result.

### catmullRom

```swift
@pure
```

Evaluates a Catmull-Rom spline segment.

**Returns:** The result.

### rayPlane

```swift
@pure
```

Returns where a ray meets a plane, as a distance along the ray.

**Parameters**

- `origin`: The ray's start.
- `direction`: The ray's direction; `t` is in its units.
- `point`: A point of the plane.
- `normal`: The plane's normal.

**Returns:** `t >= 0`, or nil when the ray misses.

```swift
import Math
print(Math.rayPlane(Vector.zero, Vector.yAxis, Vector(0, 2, 0), Vector.yAxis))   // 2
```

### raySphere

```swift
@pure
```

Returns the nearest point where a ray meets a sphere, as a distance along the ray.

**Parameters**

- `origin`: The ray's start.
- `direction`: The ray's direction.
- `center`: The sphere's center.
- `radius`: The sphere's radius.

**Returns:** The nearest `t >= 0`, or nil.

```swift
import Math
print(Math.raySphere(Vector.zero, Vector.xAxis, Vector(5, 0, 0), 1))   // 4
```

### rayBox

```swift
@pure
```

Returns the nearest point where a ray meets an axis-aligned box.

**Parameters**

- `origin`: The ray's start.
- `direction`: The ray's direction.
- `min`: The box's lowest corner.
- `max`: The box's highest corner.

**Returns:** The nearest `t >= 0`, or nil.

```swift
import Math
print(Math.rayBox(Vector.zero, Vector.xAxis, Vector(2, -1, -1), Vector(3, 1, 1)))   // 2
```

### rayTriangle

```swift
@pure
```

Returns where a ray meets a triangle, as a distance along the ray.

**Parameters**

- `origin`: The ray's start.
- `direction`: The ray's direction.
- `a`: The first corner.
- `b`: The second corner.
- `c`: The third corner.

**Returns:** `t >= 0`, or nil.

```swift
import Math
print(Math.rayTriangle(Vector(0.2, 0.2, -1), Vector.zAxis, Vector.zero, Vector.xAxis, Vector.yAxis))   // 1
```

### closestPointOnSegment

```swift
@pure
```

Returns the point of a segment closest to a point.

**Parameters**

- `p`: The point.
- `a`: The segment's start.
- `b`: The segment's end.

**Returns:** The closest point.

```swift
import Math
print(Math.closestPointOnSegment(Vector(1, 5, 0), Vector.zero, Vector(2, 0, 0)))   // 1, 0, 0
```

### Easing.linear

```swift
linear: @pure @bounded (Any, Double) -> Double
```

Returns `t` unchanged.

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.linear(0)), Math.round(Math.Easing.linear(1)))   // 0 1
```

### Easing.inQuad

```swift
inQuad: @pure @bounded (Any, Double) -> Double
```

Returns the quad curve, easing in (slow at the start).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inQuad(0)), Math.round(Math.Easing.inQuad(1)))   // 0 1
```

### Easing.outQuad

```swift
outQuad: @pure @bounded (Any, Double) -> Double
```

Returns the quad curve, easing out (slow at the end).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.outQuad(0)), Math.round(Math.Easing.outQuad(1)))   // 0 1
```

### Easing.inOutQuad

```swift
inOutQuad: @pure @bounded (Any, Double) -> Double
```

Returns the quad curve, easing in and out (slow at both ends).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inOutQuad(0)), Math.round(Math.Easing.inOutQuad(1)))   // 0 1
```

### Easing.inCubic

```swift
inCubic: @pure @bounded (Any, Double) -> Double
```

Returns the cubic curve, easing in (slow at the start).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inCubic(0)), Math.round(Math.Easing.inCubic(1)))   // 0 1
```

### Easing.outCubic

```swift
outCubic: @pure @bounded (Any, Double) -> Double
```

Returns the cubic curve, easing out (slow at the end).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.outCubic(0)), Math.round(Math.Easing.outCubic(1)))   // 0 1
```

### Easing.inOutCubic

```swift
inOutCubic: @pure @bounded (Any, Double) -> Double
```

Returns the cubic curve, easing in and out (slow at both ends).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inOutCubic(0)), Math.round(Math.Easing.inOutCubic(1)))   // 0 1
```

### Easing.inQuart

```swift
inQuart: @pure @bounded (Any, Double) -> Double
```

Returns the quart curve, easing in (slow at the start).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inQuart(0)), Math.round(Math.Easing.inQuart(1)))   // 0 1
```

### Easing.outQuart

```swift
outQuart: @pure @bounded (Any, Double) -> Double
```

Returns the quart curve, easing out (slow at the end).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.outQuart(0)), Math.round(Math.Easing.outQuart(1)))   // 0 1
```

### Easing.inOutQuart

```swift
inOutQuart: @pure @bounded (Any, Double) -> Double
```

Returns the quart curve, easing in and out (slow at both ends).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inOutQuart(0)), Math.round(Math.Easing.inOutQuart(1)))   // 0 1
```

### Easing.inQuint

```swift
inQuint: @pure @bounded (Any, Double) -> Double
```

Returns the quint curve, easing in (slow at the start).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inQuint(0)), Math.round(Math.Easing.inQuint(1)))   // 0 1
```

### Easing.outQuint

```swift
outQuint: @pure @bounded (Any, Double) -> Double
```

Returns the quint curve, easing out (slow at the end).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.outQuint(0)), Math.round(Math.Easing.outQuint(1)))   // 0 1
```

### Easing.inOutQuint

```swift
inOutQuint: @pure @bounded (Any, Double) -> Double
```

Returns the quint curve, easing in and out (slow at both ends).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inOutQuint(0)), Math.round(Math.Easing.inOutQuint(1)))   // 0 1
```

### Easing.inSine

```swift
inSine: @pure @bounded (Any, Double) -> Double
```

Returns the sine curve, easing in (slow at the start).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inSine(0)), Math.round(Math.Easing.inSine(1)))   // 0 1
```

### Easing.outSine

```swift
outSine: @pure @bounded (Any, Double) -> Double
```

Returns the sine curve, easing out (slow at the end).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.outSine(0)), Math.round(Math.Easing.outSine(1)))   // 0 1
```

### Easing.inOutSine

```swift
inOutSine: @pure @bounded (Any, Double) -> Double
```

Returns the sine curve, easing in and out (slow at both ends).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inOutSine(0)), Math.round(Math.Easing.inOutSine(1)))   // 0 1
```

### Easing.inExpo

```swift
inExpo: @pure @bounded (Any, Double) -> Double
```

Returns the expo curve, easing in (slow at the start).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inExpo(0)), Math.round(Math.Easing.inExpo(1)))   // 0 1
```

### Easing.outExpo

```swift
outExpo: @pure @bounded (Any, Double) -> Double
```

Returns the expo curve, easing out (slow at the end).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.outExpo(0)), Math.round(Math.Easing.outExpo(1)))   // 0 1
```

### Easing.inOutExpo

```swift
inOutExpo: @pure @bounded (Any, Double) -> Double
```

Returns the expo curve, easing in and out (slow at both ends).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inOutExpo(0)), Math.round(Math.Easing.inOutExpo(1)))   // 0 1
```

### Easing.inCirc

```swift
inCirc: @pure @bounded (Any, Double) -> Double
```

Returns the circ curve, easing in (slow at the start).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inCirc(0)), Math.round(Math.Easing.inCirc(1)))   // 0 1
```

### Easing.outCirc

```swift
outCirc: @pure @bounded (Any, Double) -> Double
```

Returns the circ curve, easing out (slow at the end).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.outCirc(0)), Math.round(Math.Easing.outCirc(1)))   // 0 1
```

### Easing.inOutCirc

```swift
inOutCirc: @pure @bounded (Any, Double) -> Double
```

Returns the circ curve, easing in and out (slow at both ends).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inOutCirc(0)), Math.round(Math.Easing.inOutCirc(1)))   // 0 1
```

### Easing.inBack

```swift
inBack: @pure @bounded (Any, Double) -> Double
```

Returns the back curve, easing in (slow at the start).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inBack(0)), Math.round(Math.Easing.inBack(1)))   // 0 1
```

### Easing.outBack

```swift
outBack: @pure @bounded (Any, Double) -> Double
```

Returns the back curve, easing out (slow at the end).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.outBack(0)), Math.round(Math.Easing.outBack(1)))   // 0 1
```

### Easing.inOutBack

```swift
inOutBack: @pure @bounded (Any, Double) -> Double
```

Returns the back curve, easing in and out (slow at both ends).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inOutBack(0)), Math.round(Math.Easing.inOutBack(1)))   // 0 1
```

### Easing.inElastic

```swift
inElastic: @pure @bounded (Any, Double) -> Double
```

Returns the elastic curve, easing in (slow at the start).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inElastic(0)), Math.round(Math.Easing.inElastic(1)))   // 0 1
```

### Easing.outElastic

```swift
outElastic: @pure @bounded (Any, Double) -> Double
```

Returns the elastic curve, easing out (slow at the end).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.outElastic(0)), Math.round(Math.Easing.outElastic(1)))   // 0 1
```

### Easing.inOutElastic

```swift
inOutElastic: @pure @bounded (Any, Double) -> Double
```

Returns the elastic curve, easing in and out (slow at both ends).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inOutElastic(0)), Math.round(Math.Easing.inOutElastic(1)))   // 0 1
```

### Easing.inBounce

```swift
inBounce: @pure @bounded (Any, Double) -> Double
```

Returns the bounce curve, easing in (slow at the start).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inBounce(0)), Math.round(Math.Easing.inBounce(1)))   // 0 1
```

### Easing.outBounce

```swift
outBounce: @pure @bounded (Any, Double) -> Double
```

Returns the bounce curve, easing out (slow at the end).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.outBounce(0)), Math.round(Math.Easing.outBounce(1)))   // 0 1
```

### Easing.inOutBounce

```swift
inOutBounce: @pure @bounded (Any, Double) -> Double
```

Returns the bounce curve, easing in and out (slow at both ends).

**Parameters**

- `t`: The position, from 0 through 1.

**Returns:** The eased position; 0 at 0 and 1 at 1.

```swift
import Math
print(Math.round(Math.Easing.inOutBounce(0)), Math.round(Math.Easing.inOutBounce(1)))   // 0 1
```

### shuffle

```swift
@bounded
```

Shuffles the contiguous sequence in place, respecting readonly tables.

**Parameters**

- `generator`: An isolated generator; omitted or nil uses Math's default stream.

### shuffled

```swift
@bounded
```

Returns a fresh shuffled array of the contiguous sequence, without hash entries or a metatable.

**Returns:** The shuffled copy.

### randomElement

```swift
@bounded
```

Returns one element of the contiguous sequence, or nil when empty.

**Returns:** The element, or nil.

<!-- tork doc end -->
