# frozen_string_literal: true

require "test/unit"
require "tmpdir"

class TestWin32LowIO < Test::Unit::TestCase
  def with_file(data, mode)
    Dir.mktmpdir do |dir|
      path = File.join(dir, "data")
      File.binwrite(path, data)
      File.open(path, mode) {|file| yield file }
    end
  end

  def with_dup(io)
    copy = io.dup
    yield copy
  ensure
    copy&.close
  end

  def test_text_ctrl_z
    data = "abc\x1aignored\r\n"
    with_file(data, "r") do |file|
      assert_equal "abc", file.read
      assert_equal "", file.read
      file.rewind
      assert_equal "abc", file.read
      file.rewind
      assert_equal data, file.binmode.read
    end
  end

  def test_text_crlf_unread
    with_file("a\r\nb\r\nc\r\n", "r") do |file|
      assert_equal "a\n", file.gets
      assert_equal 3, file.pos
      assert_equal "b\r\n", file.read(3)
      assert_equal "c\n", file.gets
      file.rewind
      assert_equal "a\n", file.gets
      assert_equal "b\r\nc\r\n", file.binmode.read
    end
  end

  def test_switch_with_untranslated_lookahead
    with_file("a\r\nbc", "r") do |file|
      assert_equal "a\n", file.gets
      assert_equal "b", file.binmode.sysread(1)
    end
    with_file("a\r\nbc", "r") do |file|
      assert_equal "a\n", file.gets
      assert_equal "b", file.read(1)
      assert_equal "c", file.sysread(1)
    end
    with_file("a\r\nbc", "rb") do |file|
      assert_equal "a\r\n", file.gets
      file.ungetbyte("x")
      assert_equal "xbc", file.binmode.read
    end
  end

  def test_append_after_dup
    with_file("abc", "a+b") do |file|
      file.seek(1)
      with_dup(file) do |copy|
        assert_equal "a", copy.pread(1, 0)
        assert_equal 1, file.pos
        copy.write("d")
        copy.flush
        assert_equal 4, file.pos
        file.rewind
        assert_equal "abcd", file.read
      end
    end
  end

  def test_positional_io_and_dup
    with_file("abcdef", "r+b") do |file|
      file.seek(2)
      with_dup(file) do |copy|
        assert_equal 2, copy.pwrite("XY", 4)
        assert_equal "XY", file.pread(2, 4)
        assert_equal 2, copy.pos
        assert_raise(EOFError) { copy.pread(1, 6) }
        assert_equal 2, file.pos
        assert_equal "c", copy.read(1)
        assert_equal 3, file.pos
      end
    end
  end

  def test_positional_io_with_exclusive_lock
    with_file("abcdef", "r+b") do |file|
      assert_equal 0, file.flock(File::LOCK_EX | File::LOCK_NB)
      file.seek(2)
      assert_equal 2, file.pwrite("XY", 4)
      assert_equal "XY", file.pread(2, 4)
      assert_equal 2, file.pos
    ensure
      file.flock(File::LOCK_UN)
    end
  end

  def test_positional_io_after_dup_chain_and_reuse
    with_file("abcdef", "r+b") do |file|
      with_dup(file) do |copy|
        with_dup(copy) do |last|
          file.seek(2)
          fd = file.fileno
          File.open(file.path, "r+b") {|other| file.reopen(other) }
          assert_equal fd, file.fileno
          assert_equal 0, file.pos
          file.close
          assert_equal 2, last.pwrite("XY", 4)
          assert_equal "XY", copy.pread(2, 4)
          assert_raise(EOFError) { last.pread(1, 6) }
          assert_equal 2, copy.pos
          assert_equal "c", copy.sysread(1)
          assert_equal 3, last.pos
        end
      end
    end
  end

  def test_concurrent_positional_io_after_reopen
    with_file("0123456789", "r+b") do |file|
      assert_separately(["-", file.path], <<~'RUBY', timeout: 30)
        File.open(ARGV.fetch(0), "r+b") do |stream|
          File.open(File::NULL, "r+b") do |positioned|
            positioned.reopen(stream)
            positioned.reopen(stream) # Already sharing the same position lock.
            ready = Queue.new
            worker = Thread.new do
              ready << true
              Array.new(256) do
                positioned.pwrite("X", 8)
                positioned.pread(1, 8)
              end.join
            end
            ready.pop
            bytes = Array.new(256) do
              stream.sysseek(2)
              stream.sysread(1)
            end.join
            assert_equal "X" * 256, worker.value
            assert_equal "2" * 256, bytes
            assert_equal 3, positioned.pos
          end
        end
      RUBY
    end
  end

  def test_concurrent_truncate_and_seek
    with_file("0123456789", "r+b") do |file|
      assert_separately(["-", file.path], <<~'RUBY', timeout: 30)
        File.open(ARGV.fetch(0), "r+b") do |stream|
          copy = stream.dup
          stream.seek(9)
          copy.truncate(8)
          assert_equal 9, stream.pos
          ready = Queue.new
          worker = Thread.new do
            ready << true
            256.times {|i| copy.truncate(8 + i % 2) }
          end
          ready.pop
          bytes = Array.new(256) do
            stream.sysseek(2)
            stream.sysread(1)
          end.join
          worker.value
          assert_equal "2" * 256, bytes
          assert_equal 3, copy.pos
          assert_equal 9, copy.size
        ensure
          copy&.close
        end
      RUBY
    end
  end

  def test_invalid_offsets_do_not_append
    with_file("abc", "r+b") do |file|
      assert_raise(Errno::EINVAL) { file.pwrite("x", -1) }
      assert_raise(Errno::EINVAL) { file.pread(1, -1) }
      assert_equal "abc", file.read
    end
  end

  def test_share_delete_truncation
    Dir.mktmpdir do |dir|
      path = File.join(dir, "file")
      File.binwrite(path, "before")
      mode = File::RDWR | File::BINARY | File::SHARE_DELETE | File::TRUNC
      File.open(path, mode) do |file|
        assert_equal 0, file.size
        assert_equal 1, File.unlink(path)
      end
      assert_false File.exist?(path)
    end
  end

  def test_pipe_dup_and_reuse
    4.times do
      IO.pipe(binmode: true) do |reader, writer|
        assert_predicate reader, :close_on_exec?
        reader.close_on_exec = false
        with_dup(reader) do |copy|
          assert_predicate copy, :close_on_exec?
          assert_not_predicate reader, :close_on_exec?
          reader.close
          assert_equal :wait_readable, copy.read_nonblock(1, exception: false)
          assert_equal 1, writer.write_nonblock("x")
          assert_equal "x", copy.read_nonblock(1)
          writer.close
          assert_nil copy.read_nonblock(1, exception: false)
        end
      end
      with_file("\x1a\r\n", "rb") {|file| assert_equal "\x1a\r\n", file.read }
    end
  end

  def test_dup_during_blocking_read
    assert_separately([], <<~'RUBY', timeout: 15)
      IO.pipe(binmode: true) do |reader, writer|
        ready = Queue.new
        thread = Thread.new do
          ready << true
          reader.read(1)
        end
        ready.pop
        Thread.pass until thread.stop?
        reader.dup.close
        writer.write("x")
        assert_equal "x", thread.value
      end
    RUBY
  end

  def test_spawn_with_duplicated_pipe
    IO.pipe(binmode: true) do |reader, writer|
      with_dup(writer) do |copy|
        writer.close
        code = 'STDOUT.binmode.write("a\r\n\x1a")'
        assert system(EnvUtil.rubybin, "--disable-gems", "-e", code, out: copy)
      end
      assert_equal "a\r\n\x1a", reader.read_nonblock(4)
    end
  end
end if RUBY_PLATFORM =~ /mswin|mingw/
