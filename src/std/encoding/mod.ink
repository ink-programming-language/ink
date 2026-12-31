// std.encoding — Package root for binary endian, hex, base64, URL percent-encoding, and RFC 8259 JSON codecs.

from .endian import ByteReader, ByteWriter;
from .hex import HexError;
from .base64 import Base64Error;
from .url import UrlError;
from .json import JsonError, JsonKind, JsonValue;

public using EndianReader = ByteReader;
public using EndianWriter = ByteWriter;
public using HexDecodeError = HexError;
public using Base64DecodeError = Base64Error;
public using UrlDecodeError = UrlError;
public using JsonParseError = JsonError;
public using Json = JsonValue;
public using JsonType = JsonKind;
