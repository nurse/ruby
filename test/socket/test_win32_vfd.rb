# frozen_string_literal: true

require "test/unit"
begin
  require "socket"
rescue LoadError
end

begin
  require "fcntl"
rescue LoadError
end

class TestSocket_Win32VFD < Test::Unit::TestCase
  VFD_BASE = 65_536

  def assert_transfer(writer, reader)
    assert_equal 1, writer.write("x")
    assert_equal [[reader], [], []], IO.select([reader], nil, nil, 5)
    assert_equal "x", reader.read_nonblock(1)
  end

  def test_socketpair_for_fd
    Socket.pair(:INET, :STREAM, 0) do |a, b|
      assert_operator a.fileno, :>=, VFD_BASE
      assert_operator b.fileno, :>=, VFD_BASE
      assert_not_equal a.fileno, b.fileno
      io = IO.for_fd(a.fileno, "r+b", autoclose: false)
      assert_equal a.fileno, io.fileno
      assert_not_predicate io, :tty?
      assert_predicate io.stat, :pipe?
      assert_transfer(b, io)
      io.close
      assert_transfer(a, b)
    end
  end

  def test_accept
    TCPServer.open("127.0.0.1", 0) do |server|
      assert_operator server.fileno, :>=, VFD_BASE
      [:accept, :sysaccept].each do |method|
        TCPSocket.open("127.0.0.1", server.local_address.ip_port, connect_timeout: 5) do |client|
          assert_operator client.fileno, :>=, VFD_BASE
          assert_equal [[server], [], []], IO.select([server], nil, nil, 5)
          peer = method == :accept ? server.accept : TCPSocket.for_fd(server.sysaccept)
          begin
            assert_operator peer.fileno, :>=, VFD_BASE
            assert_predicate peer, :close_on_exec?
            assert_transfer(client, peer)
          ensure
            peer.close
          end
        end
      end
    end
  end

  def test_dup_survives_close
    Socket.pair(:INET, :STREAM, 0) do |a, b|
      copy = a.dup
      begin
        assert_not_equal a.fileno, copy.fileno
        assert_operator copy.fileno, :>=, VFD_BASE
        assert_predicate copy, :close_on_exec?
        a.close
        assert_transfer(b, copy)
        assert_transfer(copy, b)
      ensure
        copy.close
      end
    end
  end

  def test_explicit_dupfd
    omit "F_DUPFD unavailable" unless defined?(Fcntl::F_DUPFD)
    Socket.pair(:INET, :STREAM, 0) do |a, b|
      a.close_on_exec = false
      [3, VFD_BASE + 10].each do |minfd|
        copy = Socket.for_fd(a.fcntl(Fcntl::F_DUPFD, minfd))
        begin
          assert_operator copy.fileno, :>=, minfd
          assert_operator copy.fileno, :<, VFD_BASE if minfd == 3
          assert_predicate copy, :close_on_exec?
          assert_not_predicate a, :close_on_exec?
          assert_transfer(b, copy)
        ensure
          copy.close
        end
      end
      assert_transfer(b, a)
    end
  end

  def test_reopen_file_as_socket
    Socket.pair(:INET, :STREAM, 0) do |a, b|
      File.open(File::NULL, "r+b") do |file|
        fd = file.fileno
        assert_operator fd, :<, VFD_BASE
        file.reopen(a)
        assert_equal fd, file.fileno
        a.close
        assert_transfer(b, file)
        File.open(__FILE__, "rb") {|orig| file.reopen(orig) }
        assert_equal fd, file.fileno
        assert_raise(Errno::EBADF) { Socket.for_fd(fd) }
        assert_equal File.binread(__FILE__, 1), file.read(1)
      end
    end
  end

  def test_reopen_socket_as_file
    Socket.pair(:INET, :STREAM, 0) do |a, b|
      fd = a.fileno
      File.open(__FILE__, "rb") {|file| a.reopen(file) }
      b.close
      assert_equal fd, a.fileno
      assert_predicate a.stat, :file?
      assert_raise(Errno::EBADF) { Socket.for_fd(fd) }
      assert_equal File.binread(__FILE__, 1), a.read(1)
    end
  end

  def test_close_and_reuse
    8.times do
      fd = Socket.open(:INET, :STREAM) do |sock|
        assert_operator sock.fileno, :>=, VFD_BASE
        assert_predicate sock, :close_on_exec?
        sock.close_on_exec = false
        assert_not_predicate sock, :close_on_exec?
        sock.fileno
      end
      assert_raise(Errno::EBADF) { Socket.for_fd(fd) }
      assert_raise(Errno::EBADF) { IO.for_fd(fd) }
    end
  end
end if defined?(Socket) && RUBY_PLATFORM =~ /mswin|mingw/
