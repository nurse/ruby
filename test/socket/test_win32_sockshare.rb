# frozen_string_literal: true

require "test/unit"
begin
  require "socket"
rescue LoadError
end

class TestSocket_Win32SharedFlags < Test::Unit::TestCase
  def assert_shared_nonblock(original, copy, peer)
    # Wake a stale blocking read so a regression fails instead of hanging.
    wakeup = Thread.new do
      sleep 5
      peer.write("x")
    end
    assert_equal :wait_readable, copy.read_nonblock(1, exception: false)
    copy.close
    # IO::Buffer#read performs one read without first setting O_NONBLOCK.
    assert_equal(-Errno::EWOULDBLOCK::Errno, IO::Buffer.new(1).read(original))
  ensure
    wakeup&.kill&.join
    copy.close unless copy.closed?
  end

  def test_dup_shares_nonblock
    Socket.pair(:INET, :STREAM, 0) do |a, b|
      assert_shared_nonblock(a, a.dup, b)
    end
  end

  def test_reopen_shares_nonblock
    Socket.pair(:INET, :STREAM, 0) do |a, b|
      File.open(File::NULL, "r+b") do |file|
        file.reopen(a)
        assert_shared_nonblock(file, a, b)
      end
    end
  end
end if defined?(Socket) && RUBY_PLATFORM =~ /mswin|mingw/
