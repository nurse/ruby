# frozen_string_literal: true
require "test/unit"
require "tmpdir"

class TestWin32NativeLowIO < Test::Unit::TestCase
  require "-test-/win32/lowio"
  Native = Bug::Win32::LowIO
  DATA_BYTES = "a\r\nb\x1ac"

  def with_file
    Dir.mktmpdir do |dir|
      path = File.join(dir, "data")
      File.binwrite(path, DATA_BYTES)
      File.open(path, "rb") {|file| yield file }
    end
  end

  def test_external_setmode
    with_file do |file|
      fd = file.fileno
      assert_equal false, Native.text?(fd)
      assert_equal false, Native.crt_set_text(fd, true)
      assert_equal true, Native.text?(fd)
      assert_equal "a\nb", Native.crt_read(fd)
      file.rewind
      assert_equal true, Native.crt_set_text(fd, false)
      assert_equal false, Native.text?(fd)
      assert_equal DATA_BYTES, Native.crt_read(fd)
    end
  end

  def test_external_dup2_reuses_fd
    with_file do |file|
      File.open(__FILE__, "rb") do |target|
        fd = target.fileno
        assert_equal false, Native.text?(fd)
        [true, false, true].each do |text|
          file.rewind
          Native.crt_set_text(file.fileno, text)
          Native.crt_dup2(file.fileno, fd)
          target.close_on_exec = true
          assert_equal text, Native.text?(fd)
          assert_equal(text ? "a\nb" : DATA_BYTES, Native.crt_read(fd))
        end
      end
    end
  end

  def test_probe_preserves_utf8_translation
    Dir.mktmpdir do |dir|
      path = File.join(dir, "data")
      File.binwrite(path, "A\u3042")
      File.open(path, "rb") do |file|
        fd = file.fileno
        omit "CRT lacks _O_U8TEXT" unless Native.crt_set_u8text(fd)
        assert_equal true, Native.text?(fd)
        assert_equal "A\0\x42\x30".b, Native.crt_read(fd)
      end
    end
  end

  def test_no_spare_crt_fd
    Dir.mktmpdir do |dir|
      path = File.join(dir, "data")
      File.binwrite(path, "a\r\nb\r\nc\r\n")
      exact_mode = File.open(path, "rb") do |probe|
        Native.crt_reports_u8text?(probe.fileno)
      end
      assert_separately(["-", path, exact_mode.to_s], <<~'RUBY', timeout: 30)
        require "-test-/win32/lowio"
        native = Bug::Win32::LowIO
        File.open(ARGV.fetch(0), "r") do |file|
          fd = file.fileno
          GC.disable # A finalizer could free a descriptor during the test.
          native.without_spare_fd(fd) do
            assert_equal "a\n", file.gets
            assert_equal 3, file.pos
            file.rewind
            assert_equal "a\n", file.gets
            assert_equal "b\r\n", file.read(3)
            assert_equal "c\n", file.gets
            file.rewind
            assert_equal "a\n", file.gets
            assert_equal "b\r\nc\r\n", file.binmode.read
            file.rewind
            assert_equal "a\r\n", file.gets
            assert_equal 3, file.pos
            # With no free fd the public mode query is available only
            # when the CRT reports the previous Unicode mode exactly.
            next unless ARGV[1] == "true"
            native.crt_set_text(fd, true)
            assert_equal true, native.text?(fd)
            native.crt_set_text(fd, false)
            assert_equal false, native.text?(fd)
            file.seek(6)
            assert_equal true, native.crt_set_u8text(fd)
            assert_equal true, native.text?(fd)
            assert_equal "c\0\n\0", native.crt_read(fd)
            native.crt_set_text(fd, false)
          end
          file.dup.close
        end
      RUBY
    end
  end

  def test_no_spare_fd_character_device
    assert_separately([], <<~'RUBY', timeout: 30)
      require "-test-/win32/lowio"
      File.open(File::NULL, "wb") do |nul|
        GC.disable
        Bug::Win32::LowIO.without_spare_fd(nul.fileno) do
          assert_equal 1, nul.syswrite("x")
        end
      end
    RUBY
  end

  def test_close_on_exec_during_blocking_crt_read
    assert_separately([], <<~'RUBY', timeout: 15)
      require "-test-/win32/lowio"
      native = Bug::Win32::LowIO
      IO.pipe(binmode: true) do |reader, writer|
        native.crt_replace_pipe(reader.fileno, writer.fileno)
        reader.close_on_exec = true
        native.crt_set_text(reader.fileno, true)
        buffer = IO::Buffer.new(4)
        thread = Thread.new { buffer.read(reader) }
        Thread.pass until buffer.locked? || !thread.alive?
        assert_predicate buffer, :locked?
        # Holding the fd lock during the read would prevent reaching syswrite.
        assert_predicate reader, :close_on_exec?
        writer.syswrite("a\r\nb")
        writer.close
        assert_equal 3, thread.value
        assert_equal "a\nb", buffer.get_string(0, 3)
      end
    RUBY
  end

  def test_binary_read_does_not_lock_crt_pipe
    assert_separately([], <<~'RUBY', timeout: 15)
      require "-test-/win32/lowio"
      native = Bug::Win32::LowIO
      IO.pipe(binmode: true) do |reader, writer|
        native.crt_replace_pipe(reader.fileno, writer.fileno)
        buffer = IO::Buffer.new(4)
        thread = Thread.new { buffer.read(reader) }
        Thread.pass until buffer.locked? || !thread.alive?
        assert_predicate buffer, :locked?
        # CRT _read would keep the fd lock needed by _setmode.
        assert_false native.crt_set_text(reader.fileno, false)
        writer.syswrite("a\r\nb")
        writer.close
        assert_equal 4, thread.value
        assert_equal "a\r\nb", buffer.get_string
      end
    RUBY
  end

  def test_external_dup2_pipe_mode
    # IO::Buffer performs a single read without changing the CRT text mode.
    buffer = IO::Buffer.new(4)
    IO.pipe(binmode: true) do |reader, writer|
      Native.crt_replace_pipe(reader.fileno, writer.fileno)
      writer.syswrite("a\r\nb")
      writer.close
      Native.crt_set_text(reader.fileno, true)
      assert_equal 3, buffer.read(reader)
      assert_equal "a\nb", buffer.get_string(0, 3)
    end
    IO.pipe(binmode: true) do |reader, writer|
      writer.write("a\r\nb")
      writer.close
      with_file do |file|
        Native.crt_dup2(reader.fileno, file.fileno)
        Native.crt_set_text(file.fileno, true)
        assert_equal 4, buffer.read(file)
        assert_equal "a\r\nb", buffer.get_string
      end
    end
  end

  def test_borrowed_handle
    with_file do |file|
      fd = file.fileno
      handle = Native.crt_handle(fd)
      assert_equal handle, Native.handle(fd)
      Native.with_wrap(fd) do |wrapped|
        assert_not_equal fd, wrapped
        assert_equal handle, Native.handle(wrapped)
        assert_not_equal handle, Native.crt_handle(wrapped)
        IO.open(wrapped, "rb", autoclose: false) do |io|
          assert_predicate io, :close_on_exec?
          io.close_on_exec = false
          assert_equal true, Native.crt_inheritable?(fd)
          assert_equal false, Native.crt_inheritable?(wrapped)
          file.close_on_exec = true
          assert_predicate io, :close_on_exec?
          assert_equal "a", io.sysread(1)
          assert_equal 1, file.pos
          io.dup.close
        end
      end
      assert_equal handle, Native.crt_handle(fd)
      assert_equal DATA_BYTES.byteslice(1..), Native.crt_read(fd)
    end
  end
end if RUBY_PLATFORM =~ /mswin|mingw/
