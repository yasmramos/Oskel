# Pins the diagnostic an unknown type name carries when the name was expected to
# come from an import (BACKLOG item 17).
#
# The parse-time type check runs before the import is resolved, so a name that a
# module should have declared is reported as "unknown type name". The message
# names what the pre-scan probed, and the failure of a probe that could not
# parse its module, so the cause is visible instead of the symptom.
#
# Registered by CMakeLists.txt. Expects:
#   -DOSKEL_EXE=<path to the oskel executable>

if(NOT DEFINED OSKEL_EXE)
  message(FATAL_ERROR "run_import_diagnostic_case.cmake requires OSKEL_EXE")
endif()

set(work "${CMAKE_CURRENT_BINARY_DIR}/import_diagnostic")
file(MAKE_DIRECTORY "${work}")

# `import a.B` names a module, not a member of `a`: the annotation has no type
# to bind to, and the hint must say which path was probed.
file(WRITE "${work}/wrong_path.oskl"
     "import mod.Dog;\n\nfn pet(d: Dog): string {\n  return d.name;\n}\n")

# A module that fails to parse declares nothing, so the annotation fails before
# the compiler ever loads it. The probe's error carries the module's own file,
# line and reason.
file(WRITE "${work}/broken.oskl"
     "struct Point {\n  x: int,\n  y: int,\n}\n\nclass Dog {\n  name: string;\n}\n")
file(WRITE "${work}/broken_user.oskl"
     "import broken;\n\nfn pet(d: Dog): string {\n  return d.name;\n}\n")

# The control: an import that does work binds the class, and its annotation is
# accepted, so the hint never appears.
file(WRITE "${work}/good.oskl"
     "class Dog {\n  name: string;\n  fn init(name: string): void {\n    self.name = name;\n  }\n  fn speak(): string {\n    return \"woof\";\n  }\n}\n")
file(WRITE "${work}/good_user.oskl"
     "import good.*;\n\nfn pet(d: Dog): string {\n  return d.speak();\n}\n\nprint(pet(Dog(\"rex\")));\n")

# Runs `oskel <file>` and requires exit 65 and every `expect` substring in the
# stderr text.
function(expect_rejected name)
  execute_process(
    COMMAND "${OSKEL_EXE}" "${work}/${name}.oskl"
    WORKING_DIRECTORY "${work}"
    RESULT_VARIABLE code
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err)
  if(NOT code EQUAL 65)
    message(FATAL_ERROR
      "`oskel ${name}.oskl` exited ${code}, expected 65\n"
      "--- stdout ---\n${out}\n--- stderr ---\n${err}")
  endif()
  foreach(pattern ${ARGN})
    if(NOT err MATCHES "${pattern}")
      message(FATAL_ERROR
        "`oskel ${name}.oskl` did not report '${pattern}':\n${err}")
    endif()
  endforeach()
endfunction()

expect_rejected(wrong_path
  "unknown type name, found 'Dog'"
  "this file imports: mod.Dog")

expect_rejected(broken_user
  "unknown type name, found 'Dog'"
  "probing the import failed at"
  "expected ';' or '}' after the struct field")

execute_process(
  COMMAND "${OSKEL_EXE}" "${work}/good_user.oskl"
  WORKING_DIRECTORY "${work}"
  RESULT_VARIABLE code
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err)
if(NOT code EQUAL 0 OR NOT out STREQUAL "woof\n")
  message(FATAL_ERROR
    "`oskel good_user.oskl` exited ${code} and printed '${out}', expected 0 and 'woof'\n"
    "--- stderr ---\n${err}")
endif()
