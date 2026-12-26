# frozen_string_literal: true

require "test/unit"
require "tmpdir"

class TestWin32Stdio < Test::Unit::TestCase
  # Ruby keeps the CRT standard descriptors alive on IO#close. Use a helper
  # process to pass genuinely missing Win32 handles to the next interpreter.
  def test_unattached_and_redirected_stdio
    launcher = <<~'CODE'
      require "-test-/win32/lowio"
      Bug::Win32::LowIO.clear_std_handles(ARGV.last.to_i)
      exit system(*ARGV)
    CODE
    probe = <<~'CODE'
      abort unless [STDIN, STDOUT, STDERR].map(&:fileno) == [0, 1, 2]
      abort unless STDIN.binmode.read == (ARGV[0].to_i[0] == 1 ? "" : "input")
      abort unless STDOUT.binmode.write("out") == 3
      abort unless STDERR.binmode.write("err") == 3
      File.open(File::NULL) {|f| abort if f.fileno < 3 }
    CODE

    Dir.mktmpdir do |dir|
      input, output, error, script = %w[in out err probe.rb].map {|name| File.join(dir, name) }
      File.binwrite(input, "input")
      File.binwrite(script, probe)
      ruby = EnvUtil.rubybin
      load_path = $LOAD_PATH.map {|dir| "-I#{dir}" }
      8.times do |mask|
        ok = system(ruby, "--disable-gems", *load_path, "-e", launcher,
                    ruby, "--disable-gems", script, mask.to_s,
                    in: input, out: output, err: error)
        assert ok, "missing handle mask #{mask}: #{File.binread(error)}"
        assert_equal(mask[1] == 1 ? "" : "out", File.binread(output), "mask #{mask}")
        assert_equal(mask[2] == 1 ? "" : "err", File.binread(error), "mask #{mask}")
      end
    end
  end
end if RUBY_PLATFORM =~ /mswin|mingw/
