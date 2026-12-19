// The runtime's user-visible text, spelled once.
//
// A runtime error is observable through `pcall`, so the VM, the x86-64
// backend and the WebAssembly backend must word the same failure
// identically -- and the AOT wording must *start* with the VM's, because a
// `pcall` handler compares what it catches. The sentence used to be typed once
// per engine (`rt.fail("...")`, `addText("...")`, `pool.addString("...")`),
// which is how a reworded message diverged on one engine while the other two
// stayed right. The text lives here and every engine references the constant;
// `tests/check_message_parity.cmake` (CTest `message_parity`) fails when a
// quoted copy of one of these sentences comes back into an engine.
//
// A name ending in `Fragment` is a piece an engine concatenates (a prefix that
// a type name follows, or the `, got '` tail); the rest are whole sentences.
// The order is alphabetical so a new entry lands where a reader looks for it.
#pragma once

namespace native::messages {

inline constexpr const char* kArenaMarkExpects0Arguments = "arenaMark() expects 0 arguments";
inline constexpr const char* kArenaReleaseExpects1Argument = "arenaRelease() expects 1 argument";
inline constexpr const char* kArenaReleaseExpectsAnIntegerArgument =
    "arenaRelease() expects an integer argument";
inline constexpr const char* kArgumentFragment = " argument";
inline constexpr const char* kArrayIndexFragment = "array index ";
inline constexpr const char* kArrayIndexMustBeAnInteger = "array index must be an integer";
inline constexpr const char* kAssertionFailed = "assertion failed";

inline constexpr const char* kBitsDoubleExpects1Argument = "bitsDouble() expects 1 argument";
inline constexpr const char* kBitsDoubleExpectsAnIntegerArgument =
    "bitsDouble() expects an integer argument";
inline constexpr const char* kBitsFloatExpects1Argument = "bitsFloat() expects 1 argument";
inline constexpr const char* kBitsFloatExpectsAnIntegerArgument =
    "bitsFloat() expects an integer argument";
inline constexpr const char* kBufferExpects1Argument = "buffer() expects 1 argument";
inline constexpr const char* kBufferExpectsAnIntegerSize = "buffer() expects an integer size";
inline constexpr const char* kBufferPtrAtExpects2Arguments = "bufferPtrAt() expects 2 arguments";
inline constexpr const char* kBufferPtrAtExpectsAPointerValue =
    "bufferPtrAt() expects a pointer value";
inline constexpr const char* kBufferPtrAtExpectsAnIntegerOffset =
    "bufferPtrAt() expects an integer offset";
inline constexpr const char* kBufferPtrAtNeedsABuffer = "bufferPtrAt() needs a buffer";
inline constexpr const char* kBufferPtrAtOffsetIsOutOfRange =
    "bufferPtrAt() offset is out of range";
inline constexpr const char* kBufferPtrAtUsedAPointerAfterItWasFreed =
    "bufferPtrAt() used a pointer after it was freed";
inline constexpr const char* kBufferSizeMustNotBeNegative = "buffer() size must not be negative";
inline constexpr const char* kByteAtExpectsAnIntegerIndex = "byteAt() expects an integer index";
inline constexpr const char* kByteAtIndexOutOfRange = "byteAt() index out of range";
inline constexpr const char* kByteIndexOfByteMustBeIn0255 = "byteIndexOf() byte must be in 0..255";
inline constexpr const char* kByteIndexOfExpectsAnIntegerByte =
    "byteIndexOf() expects an integer byte";
inline constexpr const char* kByteIndexOfExpectsAnIntegerStart =
    "byteIndexOf() expects an integer start";
inline constexpr const char* kByteLenExpects1Argument = "byteLen() expects 1 argument";
inline constexpr const char* kByteLenExpectsAPointerArgument =
    "byteLen() expects a pointer argument";
inline constexpr const char* kByteLenUsedAPointerAfterItWasFreed =
    "byteLen() used a pointer after it was freed";
inline constexpr const char* kByteSliceExpectsAnIntegerEnd = "byteSlice() expects an integer end";
inline constexpr const char* kByteSliceExpectsAnIntegerStart =
    "byteSlice() expects an integer start";

inline constexpr const char* kCannotCallAValueOfType = "cannot call a value of type";
inline constexpr const char* kCannotConvert = "cannot convert '";
inline constexpr const char* kCannotConvertANonFiniteFloatToInt =
    "cannot convert a non-finite float to int";
inline constexpr const char* kCannotConvertAnEmptyStringToInt =
    "cannot convert an empty string to int";
inline constexpr const char* kCannotConvertThisStringToDouble =
    "cannot convert this string to double";
inline constexpr const char* kCannotConvertThisStringToInt = "cannot convert this string to int";
inline constexpr const char* kCannotIndexAClassInstanceUseField =
    "cannot index a class instance; use .field";
inline constexpr const char* kCannotIndexAValueOfType = "cannot index a value of type";
inline constexpr const char* kCannotIterateOverAValueOfType = "cannot iterate over a value of type";
inline constexpr const char* kCannotReadFile = "cannot read file '";
inline constexpr const char* kCannotReadTheCurrentDirectory = "cannot read the current directory";
inline constexpr const char* kCannotSeekInFile = "cannot seek in file";
inline constexpr const char* kCannotSetAFieldOnAValueOfType =
    "cannot set a field on a value of type";
inline constexpr const char* kCannotSliceAValueOfType = "cannot slice a value of type";
inline constexpr const char* kCannotWriteFile = "cannot write file '";
inline constexpr const char* kChrCodePointIsASurrogate = "chr() code point is a surrogate";
inline constexpr const char* kChrCodePointOutOfRange = "chr() code point out of range";
inline constexpr const char* kConcatExpectsAnArray = "concat() expects an array";
inline constexpr const char* kCstrAtNeedsACstringOrBuffer = "cstrAt() needs a cstring or buffer";
inline constexpr const char* kCstrExpects1Argument = "cstr() expects 1 argument";
inline constexpr const char* kCstrExpectsAPointerArgument = "cstr() expects a pointer argument";
inline constexpr const char* kCstrUsedAPointerAfterItWasFreed =
    "cstr() used a pointer after it was freed";
inline constexpr const char* kCstringExpects1Argument = "cstring() expects 1 argument";
inline constexpr const char* kCstringExpectsAStringArgument = "cstring() expects a string argument";

inline constexpr const char* kDivisionByZero = "division by zero";
inline constexpr const char* kDlsymCannotResolve = "dlsym() cannot resolve '";
inline constexpr const char* kDoubleBitsExpects1Argument = "doubleBits() expects 1 argument";
inline constexpr const char* kDoubleBitsExpectsAFloatOrDoubleArgument =
    "doubleBits() expects a float or double argument";

inline constexpr const char* kErrorExpectsAnIntegerCode = "error() expects an integer code";
inline constexpr const char* kExpectsBetweenFragment = "() expects between ";
inline constexpr const char* kExpectsFragment = "() expects ";

inline constexpr const char* kFloatBitsExpects1Argument = "floatBits() expects 1 argument";
inline constexpr const char* kFloatBitsExpectsAFloatOrDoubleArgument =
    "floatBits() expects a float or double argument";
inline constexpr const char* kFloatIsOutOfTheIntegerRange = "float is out of the integer range";
inline constexpr const char* kFreeExpects1Argument = "free() expects 1 argument";
inline constexpr const char* kFreeExpectsAPointer = "free() expects a pointer";
inline constexpr const char* kFreeUsedAPointerAfterItWasFreed =
    "free() used a pointer after it was freed";
inline constexpr const char* kFsOpenModeMustBeRWOrA = "fsOpen() mode must be 'r', 'w' or 'a'";
inline constexpr const char* kFsSeekOriginMustBeSCOrE = "fsSeek() origin must be 's', 'c' or 'e'";

inline constexpr const char* kHasNoField = "' has no field '";

inline constexpr const char* kInsertIndexOutOfRangeLengthFragment =
    "insert() index out of range (length ";
inline constexpr const char* kIntToPtrExpects1Argument = "intToPtr() expects 1 argument";
inline constexpr const char* kIntToPtrExpectsAnIntegerToken = "intToPtr() expects an integer token";
inline constexpr const char* kIsOutOfRangeFragment = " is out of range";

inline constexpr const char* kLenIsNotDefinedForValuesOfType =
    "len() is not defined for values of type";
inline constexpr const char* kLoadByteExpects2Arguments = "loadByte() expects 2 arguments";
inline constexpr const char* kLoadByteExpectsAPointerValue = "loadByte() expects a pointer value";
inline constexpr const char* kLoadByteExpectsAnIntegerIndex = "loadByte() expects an integer index";
inline constexpr const char* kLoadByteIndexFragment = "loadByte() index ";
inline constexpr const char* kLoadByteNeedsACstringOrBuffer =
    "loadByte() needs a cstring or buffer";
inline constexpr const char* kLoadByteUsedAPointerAfterItWasFreed =
    "loadByte() used a pointer after it was freed";
inline constexpr const char* kLogOfANonPositiveNumber = "log() of a non-positive number";

inline constexpr const char* kMapKeysMustBeStrings = "map keys must be strings";
inline constexpr const char* kMapMembershipRequiresAStringKey =
    "map membership requires a string key";
inline constexpr const char* kMemSizeExpects0Arguments = "memSize() expects 0 arguments";
inline constexpr const char* kMergeExpectsAMap = "merge() expects a map";

inline constexpr const char* kOrdExpectsASingleCharacter = "ord() expects a single character";
inline constexpr const char* kOutOfMemory = "out of memory";
inline constexpr const char* kOutOfRangeLengthFragment = " out of range (length ";

inline constexpr const char* kPadEndFillCannotBeEmpty = "padEnd() fill cannot be empty";
inline constexpr const char* kPadEndResultIsTooLarge = "padEnd() result is too large";
inline constexpr const char* kPadStartFillCannotBeEmpty = "padStart() fill cannot be empty";
inline constexpr const char* kPadStartResultIsTooLarge = "padStart() result is too large";
inline constexpr const char* kParseDoubleAtExpectsAnIntegerOffset =
    "parseDoubleAt() expects an integer offset";
inline constexpr const char* kParseDoubleAtNoNumberAtOffset = "parseDoubleAt() no number at offset";
inline constexpr const char* kParseDoubleAtOffsetOutOfRange = "parseDoubleAt() offset out of range";
inline constexpr const char* kParseIntAtExpectsAnIntegerOffset =
    "parseIntAt() expects an integer offset";
inline constexpr const char* kParseIntAtNoDigitsAtOffset = "parseIntAt() no digits at offset";
inline constexpr const char* kParseIntAtOffsetOutOfRange = "parseIntAt() offset out of range";
inline constexpr const char* kPcallExpectsAFunctionAsItsFirstArgument =
    "pcall() expects a function as its first argument";
inline constexpr const char* kPtrToIntExpects1Argument = "ptrToInt() expects 1 argument";
inline constexpr const char* kPtrToIntExpectsAPointerArgument =
    "ptrToInt() expects a pointer argument";
inline constexpr const char* kPtrToIntUsedAPointerAfterItWasFreed =
    "ptrToInt() used a pointer after it was freed";

inline constexpr const char* kRandomBoundMustBePositive = "random() bound must be positive";
inline constexpr const char* kRandomExpectsAnIntegerArgument =
    "random() expects an integer argument";
inline constexpr const char* kRandomNeedsAnUpperBoundGreaterThanTheLowerBound =
    "random() needs an upper bound greater than the lower bound";
inline constexpr const char* kRangeBoundsMustBeIntegers = "range bounds must be integers";
inline constexpr const char* kRangeIsTooLargeToConvertToAnArray =
    "range is too large to convert to an array";
inline constexpr const char* kRangeMembershipRequiresAnInteger =
    "range membership requires an integer";
inline constexpr const char* kReduceOfAnEmptyArrayNeedsAnInitialValue =
    "reduce() of an empty array needs an initial value";
inline constexpr const char* kRemoveAtIndexOutOfRangeLengthFragment =
    "removeAt() index out of range (length ";
inline constexpr const char* kRepeatCountCannotBeNegative = "repeat() count cannot be negative";
inline constexpr const char* kRepeatResultIsTooLarge = "repeat() result is too large";
inline constexpr const char* kReplaceFirstSearchTextCannotBeEmpty =
    "replaceFirst() search text cannot be empty";
inline constexpr const char* kReplaceSearchTextCannotBeEmpty =
    "replace() search text cannot be empty";

inline constexpr const char* kSeedExpectsAnIntegerArgument = "seed() expects an integer argument";
inline constexpr const char* kSetClassExpects3Arguments = "$setClass() expects 3 arguments";
inline constexpr const char* kSetClassExpectsAClassNameString =
    "$setClass() expects a class name string";
inline constexpr const char* kSetClassExpectsAMapInstance = "$setClass() expects a map instance";
inline constexpr const char* kSetClassExpectsAMethodMap = "$setClass() expects a method map";

inline constexpr const char* kShiftCountMustBeBetween0And63 =
    "shift count must be between 0 and 63";
inline constexpr const char* kSliceEndMustBeAnInteger = "slice end must be an integer";
inline constexpr const char* kSliceStartMustBeAnInteger = "slice start must be an integer";
inline constexpr const char* kSliceStepMustBeAnInteger = "slice step must be an integer";
inline constexpr const char* kSliceStepMustNotBeZero = "slice step must not be zero";
inline constexpr const char* kSortComparatorMustReturnABool = "sort comparator must return a bool";
inline constexpr const char* kSqrtOfANegativeNumber = "sqrt() of a negative number";
inline constexpr const char* kStoreByteByteMustBeIn0255 = "storeByte() byte must be in 0..255";
inline constexpr const char* kStoreByteExpects3Arguments = "storeByte() expects 3 arguments";
inline constexpr const char* kStoreByteExpectsAPointerValue = "storeByte() expects a pointer value";
inline constexpr const char* kStoreByteExpectsAnIntegerByte = "storeByte() expects an integer byte";
inline constexpr const char* kStoreByteExpectsAnIntegerIndex =
    "storeByte() expects an integer index";
inline constexpr const char* kStoreByteIndexFragment = "storeByte() index ";
inline constexpr const char* kStoreByteNeedsABufferACstringIsReadOnly =
    "storeByte() needs a buffer (a cstring is read-only)";
inline constexpr const char* kStoreByteUsedAPointerAfterItWasFreed =
    "storeByte() used a pointer after it was freed";
inline constexpr const char* kStringIndexMustBeAnInteger = "string index must be an integer";
inline constexpr const char* kStringMembershipRequiresAStringOperand =
    "string membership requires a string operand";
inline constexpr const char* kStringsAreImmutable = "strings are immutable";
inline constexpr const char* kSumExpectsAnArrayOfNumbers = "sum() expects an array of numbers";

inline constexpr const char* kTypeHasNoMember = "type has no member";

inline constexpr const char* kUnexpectedNilNonNullAssertionFailed =
    "unexpected nil (non-null assertion '!!' failed)";
inline constexpr const char* kUnsupportedOperandTypesFor = "unsupported operand types for";
inline constexpr const char* kUnsupportedUnaryOperatorForType =
    "unsupported unary operator for type";
inline constexpr const char* kUseInfInfOrNanFragment = " (use inf, -inf or nan)";

inline constexpr const char* kWaitCannotWaitOnMoreThan64Descriptors =
    "wait() cannot wait on more than 64 descriptors";
inline constexpr const char* kWaitExpectsAnArrayOfFileHandlesOrDescriptors =
    "$wait() expects an array of file handles or descriptors";
inline constexpr const char* kWaitExpectsAnIntegerTimeout = "$wait() expects an integer timeout";

}  // namespace native::messages
