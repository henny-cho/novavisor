"""Symbol addresses and type layouts, read from the debug ELF.

Addresses come from .symtab by self-mangled name; DWARF supplies only member offsets, sizes and
enum values, matched to variables by address. Decoding an out-of-range enum raises TornRead.
"""

from __future__ import annotations

import contextlib
import re
from collections.abc import Iterator
from dataclasses import dataclass, replace
from pathlib import Path

_DW_OP_ADDR = 0x03
_ENCODING_BOOL = 0x02
_SIGNED_ENCODINGS = (0x05, 0x06, 0x0D)


def mangle(qualified: str) -> str:
    """Itanium-mangle a namespaced variable name.

    An anonymous namespace becomes the _GLOBAL__N_1 component and marks
    the whole path internal, which prefixes the terminal name with L —
    the exact shape GCC emits into .symtab.
    """
    parts = qualified.split("::")
    if len(parts) == 1:
        return qualified  # extern "C" or global scope: unmangled
    internal = "(anonymous)" in parts
    encoded = "".join(
        "12_GLOBAL__N_1" if part == "(anonymous)" else f"{len(part)}{part}"
        for part in parts[:-1]
    )
    last = parts[-1]
    return f"_ZN{encoded}{'L' if internal else ''}{len(last)}{last}E"


class TornRead(ValueError):
    """An enum field held a value outside its enumeration."""


@contextlib.contextmanager
def opened(path: Path) -> Iterator:
    """The parsed image while its file is open. One that is not whole, as while a link writes it, is a `ValueError`."""
    try:
        from elftools.common.exceptions import DWARFError, ELFError  # noqa: TID251
        from elftools.elf.elffile import ELFFile  # noqa: TID251
    except ImportError as error:
        raise SystemExit(
            "symbol inspection requires the pinned pyelftools package; "
            "run novakit/python-env"
        ) from error
    with path.open("rb") as stream:
        try:
            yield ELFFile(stream)
        except (ELFError, DWARFError) as error:
            raise ValueError(f"{path}: not a whole image ({error}); rebuild it") from error


def section(image, name: str):
    found = image.get_section_by_name(name)
    if found is None:
        raise ValueError(f"{image.stream.name}: no {name} section; rebuild it")
    return found


def symbols_of(image) -> SymbolTable:
    return SymbolTable({
        symbol.name: (symbol["st_value"], symbol["st_size"])
        for symbol in section(image, ".symtab").iter_symbols()
        if symbol.name
    })


class SymbolTable:
    """An image's .symtab, and what can be answered from it alone, without DWARF."""

    def __init__(self, entries: dict[str, tuple[int, int]]):
        self.entries = entries

    def has(self, qualified: str) -> bool:
        """Is this variable in the image?"""
        return mangle(qualified) in self.entries

    def has_function(self, qualified: str) -> bool:
        """Is this function in the image? Same prefix rule as address_of."""
        prefix = mangle(qualified)
        return any(name.startswith(prefix) for name in self.entries)

    def address_of(self, qualified: str) -> int:
        """A function's entry address, by qualified name; an overloaded name is refused.

        Matches the name's variable mangling as a prefix, so parameter types need no encoding.
        """
        prefix = mangle(qualified)
        matches = sorted(name for name in self.entries if name.startswith(prefix))
        if not matches:
            raise KeyError(f"function not in .symtab: {qualified} ({prefix}...)")
        addresses = {self.entries[name][0] for name in matches}
        if len(addresses) > 1:
            raise KeyError(f"{qualified} is overloaded; cannot pick one: {matches}")
        return addresses.pop()

    def extent_of(self, qualified: str) -> tuple[int, int]:
        """Where a variable lives and how many bytes it spans, from .symtab alone."""
        mangled = mangle(qualified)
        if mangled not in self.entries:
            raise KeyError(f"variable not in .symtab: {qualified} ({mangled})")
        return self.entries[mangled]


@dataclass(frozen=True)
class TypeInfo:
    kind: str  # uint | int | bool | enum | pointer | array | struct | optional | bounded
    size: int
    name: str = ""
    fields: tuple[Field, ...] = ()  # struct; optional: value, engaged flag; bounded: items, count
    element: TypeInfo | None = None  # array
    count: int = 0  # array
    stride: int = 0  # bytes one array element occupies, when padding makes it more than `size`
    enumerators: tuple[tuple[int, str], ...] = ()  # enum
    index: str = ""  # array: the domain its entries are addressed by, where the type names one

    @property
    def step(self) -> int:
        """Bytes from one array element of this type to the next."""
        return self.stride or self.size


@dataclass(frozen=True)
class Field:
    name: str
    offset: int
    type: TypeInfo


@dataclass(frozen=True)
class ResolvedSymbol:
    name: str
    address: int
    size: int
    type: TypeInfo


def decode(info: TypeInfo, view: bytes | memoryview, *, fields: tuple[str, ...] = ()):
    """Bytes to plain data. `fields` restricts a top-level struct decode."""
    if info.kind in ("uint", "pointer"):
        return int.from_bytes(view[: info.size], "little")
    if info.kind == "int":
        return int.from_bytes(view[: info.size], "little", signed=True)
    if info.kind == "bool":
        return view[0] != 0
    if info.kind == "enum":
        value = int.from_bytes(view[: info.size], "little")
        for number, label in info.enumerators:
            if number == value:
                return label
        raise TornRead(f"{info.name}: {value} is not an enumerator")
    if info.kind == "array":
        element = info.element
        step = element.step
        return [
            decode(element, view[index * step : index * step + element.size], fields=fields)
            for index in range(info.count)
        ]
    if info.kind == "optional":
        value, engaged = info.fields
        if view[engaged.offset] == 0:
            return None
        return decode(value.type, view[value.offset : value.offset + value.type.size], fields=fields)
    if info.kind == "bounded":
        items, count = info.fields
        filled = decode(count.type, view[count.offset : count.offset + count.type.size])
        element = items.type.element
        step = element.step
        end = items.offset + min(filled, items.type.count) * step
        return {
            "count": filled,
            "items": [
                decode(element, view[at : at + element.size], fields=fields)
                for at in range(items.offset, end, step)
            ],
        }
    if info.kind == "struct":
        return {
            member.name: decode(member.type, view[member.offset : member.offset + member.type.size])
            for member in info.fields
            if not fields or member.name in fields
        }
    raise ValueError(f"undecodable kind: {info.kind}")


class ElfIndex:
    """One parsed image: symtab addresses plus DWARF layouts, cached."""

    def __init__(self, image):
        self._elf = image
        self.symbols = symbols_of(image)
        self._symbols = self.symbols.entries
        self._variable_dies: dict[int, object] | None = None
        self._enum_dies: dict[str, tuple[tuple[int, str], ...]] | None = None
        self._struct_dies: dict[str, list[object]] | None = None
        self._function_dies: dict[int, object] | None = None
        self._types: dict[int, TypeInfo] = {}

    def resolve(self, qualified: str) -> ResolvedSymbol:
        mangled = mangle(qualified)
        if mangled not in self._symbols:
            raise KeyError(f"symbol not in .symtab: {qualified} ({mangled})")
        address, size = self._symbols[mangled]
        die = self._variables().get(address)
        if die is None:
            raise KeyError(f"no DWARF variable at {address:#x} for {qualified}")
        info = self._type_of(die)
        return ResolvedSymbol(qualified, address, size or info.size, info)

    def parameters(self, qualified: str) -> tuple[tuple[str, int], ...]:
        """A function's parameters in order, each its name and size; KeyError if the image has no such entry."""
        die = self._functions().get(self.symbols.address_of(qualified))
        if die is None:
            raise KeyError(f"no DWARF function for {qualified}")
        taken = [_origin(child) for child in die.iter_children() if child.tag == "DW_TAG_formal_parameter"]
        return tuple((_name_of(parameter), self._type_of(parameter).size) for parameter in taken)

    def enum_labels(self, qualified: str) -> dict[int, str]:
        """A firmware enum's enumerators, by its qualified name; KeyError if the image has none."""
        labels = self._enums().get(qualified)
        if labels is None:
            raise KeyError(f"enumeration not in DWARF: {qualified}")
        return dict(labels)

    def instances(self, qualified: str) -> dict[int, str]:
        """Every namespace-level object of one struct type, by address, as `variable[index]`.

        Anonymous namespaces drop out of the name.
        """
        wanted = {self._resolve_type(die) for die in self._structs().get(qualified, ())}
        found: dict[int, str] = {}
        for address, die in self._variables().items():
            try:
                info = self._type_of(die)
            except ValueError:
                continue  # a shape this reader does not decode holds none of these
            name = _qualified_name(die)
            if info in wanted:
                found[address] = name
            elif info.kind == "array" and replace(info.element, stride=0) in wanted:
                step = info.element.step
                found |= {address + index * step: f"{name}[{index}]" for index in range(info.count)}
        return found

    # ---------------- DWARF walking ----------------

    def _enums(self) -> dict[str, tuple[tuple[int, str], ...]]:
        if self._enum_dies is None:
            self._walk()
        return self._enum_dies

    def _variables(self) -> dict[int, object]:
        """Address -> variable DIE for every namespace-level definition."""
        if self._variable_dies is None:
            self._walk()
        return self._variable_dies

    def _structs(self) -> dict[str, list[object]]:
        """Qualified name -> every defining DIE of that class (one per unit that uses it)."""
        if self._struct_dies is None:
            self._walk()
        return self._struct_dies

    def _functions(self) -> dict[int, object]:
        """Entry address -> function DIE for every namespace-level definition."""
        if self._function_dies is None:
            self._walk()
        return self._function_dies

    def _walk(self) -> None:
        """Fill every table in one pass, skipping subprogram bodies and other projects'
        namespaces: every unit repeats the library's, and a type of theirs is reached by reference."""
        variables: dict[int, object] = {}
        enums: dict[str, tuple[tuple[int, str], ...]] = {}
        structs: dict[str, list[object]] = {}
        functions: dict[int, object] = {}

        def walk(die, scope: str) -> None:
            for child in die.iter_children():
                tag = child.tag
                if tag == "DW_TAG_variable":
                    location = child.attributes.get("DW_AT_location")
                    if location is None or not location.value:
                        continue
                    expression = location.value
                    if expression[0] != _DW_OP_ADDR or len(expression) < 9:
                        continue
                    variables[int.from_bytes(bytes(expression[1:9]), "little")] = child
                elif tag == "DW_TAG_subprogram":
                    if (entry := child.attributes.get("DW_AT_low_pc")) is not None:
                        functions[entry.value] = child
                elif tag == "DW_TAG_enumeration_type":
                    name = _name_of(child)
                    if not name:
                        continue  # an unnamed enum has no name to ask for
                    enums.setdefault(f"{scope}{name}", _enumerators_of(child))
                elif tag in ("DW_TAG_namespace", "DW_TAG_structure_type", "DW_TAG_class_type"):
                    name = _name_of(child)
                    if not scope and tag == "DW_TAG_namespace" and name not in ("", "nova"):
                        continue
                    if name and tag != "DW_TAG_namespace" and "DW_AT_declaration" not in child.attributes:
                        structs.setdefault(f"{scope}{name}", []).append(child)
                    walk(child, f"{scope}{name}::" if name else scope)

        for cu in self._elf.get_dwarf_info().iter_CUs():
            walk(cu.get_top_DIE(), "")
        self._variable_dies = variables
        self._enum_dies = enums
        self._struct_dies = structs
        self._function_dies = functions

    def _type_of(self, die) -> TypeInfo:
        # The two-DIE pattern: the defining DIE holds the location, the
        # declaring DIE (via DW_AT_specification) holds the type. A shape
        # this cannot describe raises ValueError, not KeyError: KeyError
        # means "not in this image", and a reader may skip that.
        while "DW_AT_type" not in die.attributes:
            if "DW_AT_specification" not in die.attributes:
                raise ValueError("variable DIE has neither type nor specification")
            die = die.get_DIE_from_attribute("DW_AT_specification")
        return self._resolve_type(die.get_DIE_from_attribute("DW_AT_type"))

    def _resolve_type(self, die) -> TypeInfo:
        cached = self._types.get(die.offset)
        if cached is not None:
            return cached
        info = self._build_type(die)
        self._types[die.offset] = info
        return info

    def _build_type(self, die) -> TypeInfo:
        tag = die.tag
        if tag in ("DW_TAG_typedef", "DW_TAG_const_type", "DW_TAG_volatile_type"):
            return self._resolve_type(die.get_DIE_from_attribute("DW_AT_type"))
        if tag in ("DW_TAG_pointer_type", "DW_TAG_reference_type", "DW_TAG_rvalue_reference_type"):
            size = die.attributes.get("DW_AT_byte_size")
            return TypeInfo("pointer", 8 if size is None else size.value)
        if tag == "DW_TAG_base_type":
            size = die.attributes["DW_AT_byte_size"].value
            encoding = die.attributes["DW_AT_encoding"].value
            if encoding == _ENCODING_BOOL:
                return TypeInfo("bool", size)
            kind = "int" if encoding in _SIGNED_ENCODINGS else "uint"
            return TypeInfo(kind, size, name=_name_of(die))
        if tag == "DW_TAG_enumeration_type":
            size = die.attributes["DW_AT_byte_size"].value
            return TypeInfo("enum", size, name=_name_of(die), enumerators=_enumerators_of(die))
        if tag == "DW_TAG_array_type":
            element = self._resolve_type(die.get_DIE_from_attribute("DW_AT_type"))
            count = 0
            for child in die.iter_children():
                if child.tag != "DW_TAG_subrange_type":
                    continue
                if "DW_AT_count" in child.attributes:
                    count = child.attributes["DW_AT_count"].value
                elif "DW_AT_upper_bound" in child.attributes:
                    count = child.attributes["DW_AT_upper_bound"].value + 1
            return TypeInfo("array", element.step * count, element=element, count=count)
        if tag in ("DW_TAG_structure_type", "DW_TAG_class_type", "DW_TAG_union_type"):
            return self._build_struct(die)
        raise ValueError(f"unsupported DWARF type tag: {tag}")

    def _bounded(self, die, members: list[Field], size: int) -> TypeInfo:
        """nova::BoundedVec<T, N>: raw bytes holding `count_` elements of T, which the template names."""
        element = self._resolve_type(_type_param(die))
        capacity = _template_param(die, "DW_TAG_template_value_param").attributes["DW_AT_const_value"].value
        by_name = {member.name: member for member in members}
        items = TypeInfo("array", element.step * capacity, element=element, count=capacity)
        count = by_name["count_"]
        return TypeInfo(
            "bounded",
            size,
            fields=(Field("items", by_name["bytes_"].offset, items), Field("count", count.offset, count.type)),
        )

    def _build_struct(self, die) -> TypeInfo:
        size = die.attributes.get("DW_AT_byte_size")
        members: list[Field] = []
        for child in die.iter_children():
            if child.tag == "DW_TAG_inheritance":
                base = self._resolve_type(child.get_DIE_from_attribute("DW_AT_type"))
                offset = _member_offset(child)
                if base.kind == "struct":
                    members.extend(
                        Field(inherited.name, offset + inherited.offset, inherited.type)
                        for inherited in base.fields
                    )
                else:
                    # The base already collapsed to a value (an unwrapped
                    # __atomic_base): keep it as the inherited payload.
                    members.append(Field("_base", offset, base))
            elif child.tag == "DW_TAG_member" and (
                "DW_AT_data_member_location" in child.attributes or die.tag == "DW_TAG_union_type"
            ):
                members.append(
                    Field(
                        _name_of(child),
                        _member_offset(child),
                        self._resolve_type(child.get_DIE_from_attribute("DW_AT_type")),
                    )
                )
        # Transparent wrappers (std::array's _M_elems, std::atomic's _M_i,
        # single-member models like Ownership or TimerQueue) add depth
        # without information: a lone member at offset 0 IS the value.
        # A padded wrapper (a per-core slot aligned to a cache line) keeps its size as the stride.
        if len(members) == 1 and members[0].offset == 0:
            inner = members[0].type
            if _name_of(die).startswith("DomainArray<"):
                inner = replace(inner, index=_domain_of(die))
            padded = 0 if size is None else size.value
            return replace(inner, stride=padded) if padded > inner.size else inner
        if _name_of(die).startswith("optional<"):
            return _optional(members, 0 if size is None else size.value)
        if _name_of(die).startswith("BoundedVec<"):
            return self._bounded(die, members, 0 if size is None else size.value)
        return TypeInfo(
            "struct",
            0 if size is None else size.value,
            name=_name_of(die),
            fields=tuple(members),
        )


def _template_param(die, tag: str) -> object:
    """A class template's first parameter of one kind."""
    return next(child for child in die.iter_children() if child.tag == tag)


def _type_param(die) -> object:
    return _template_param(die, "DW_TAG_template_type_param").get_DIE_from_attribute("DW_AT_type")


def _domain_of(die) -> str:
    """The domain of a nova::DomainArray<Index<Tag, N>, T>, as its tag names it: VmTag is Vm."""
    return _name_of(_type_param(_type_param(die))).removesuffix("Tag")


def _optional(members: list[Field], size: int) -> TypeInfo:
    """libstdc++'s std::optional: _M_payload is a union holding _M_value, and _M_engaged follows it."""
    by_name = {member.name: member for member in members}
    payload, engaged = by_name["_M_payload"], by_name["_M_engaged"]
    value = {member.name: member for member in payload.type.fields}["_M_value"]
    return TypeInfo(
        "optional",
        size,
        fields=(
            Field("value", payload.offset + value.offset, value.type),
            Field("engaged", engaged.offset, engaged.type),
        ),
    )


def _qualified_name(die) -> str:
    """A variable's scoped name: the declaring DIE's name under every named namespace and class above it."""
    while "DW_AT_name" not in die.attributes and "DW_AT_specification" in die.attributes:
        die = die.get_DIE_from_attribute("DW_AT_specification")
    parts = [_name_of(die)]
    parent = die.get_parent()
    while parent is not None and parent.tag in ("DW_TAG_namespace", "DW_TAG_structure_type", "DW_TAG_class_type"):
        if name := _name_of(parent):
            parts.append(name)
        parent = parent.get_parent()
    return "::".join(reversed(parts))


def _origin(die):
    """The DIE that names this one: an out-of-line copy of an inlined function points at its abstract instance."""
    while "DW_AT_name" not in die.attributes and "DW_AT_abstract_origin" in die.attributes:
        die = die.get_DIE_from_attribute("DW_AT_abstract_origin")
    return die


def _name_of(die) -> str:
    attribute = die.attributes.get("DW_AT_name")
    return attribute.value.decode() if attribute is not None else ""


def _enumerators_of(die) -> tuple[tuple[int, str], ...]:
    """An enum's values and names, without the `k` the source marks a constant with: it says nothing of the value."""
    return tuple(
        (child.attributes["DW_AT_const_value"].value, re.sub(r"^k(?=[A-Z])", "", _name_of(child)))
        for child in die.iter_children()
        if child.tag == "DW_TAG_enumerator"
    )


def _member_offset(die) -> int:
    attribute = die.attributes.get("DW_AT_data_member_location")
    return 0 if attribute is None else attribute.value
