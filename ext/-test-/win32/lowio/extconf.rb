# frozen_string_literal: true
if $mingw or $mswin
  create_makefile("-test-/win32/lowio")
end
