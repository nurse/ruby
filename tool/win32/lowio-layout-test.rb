# frozen_string_literal: true

# Run from the build directory with the just-built Ruby and socket extension.
require "socket"

@checks = 0
def check(label, expected, actual)
  raise "#{label}: expected #{expected.inspect}, got #{actual.inspect}" unless expected == actual
  @checks += 1
end

def check_fd(io, minimum)
  check("fd #{io.fileno} >= #{minimum}", true, io.fileno >= minimum)
end

windows = RUBY_PLATFORM.match?(/mswin|mingw/)
ruby = File.expand_path(ENV.fetch("RUBY", windows ? "ruby.exe" : "ruby"))
raise "missing build: #{ruby}" unless File.file?(ruby)
path = File.expand_path("lowio-test-#{Process.pid}.tmp")
fillers = []
created = false
begin
  File.open(path, "w+bx") do |source|
    created = true
    check("source in first fd block", 0, source.fileno / 64)
    source.syswrite("0123456789")
    [0, 64, 128].each do |minimum|
      # Keep the source in the first block, and allocate new fds in later ones.
      while minimum > 0 && (fillers.empty? || fillers.last.fileno < minimum - 1)
        fillers << File.open(File::NULL, "rb")
      end
      source.sysseek(7)
      copy = source.dup
      begin
        check_fd(copy, minimum)
        check("dup shares position", 7, copy.pos)
        check("pwrite size", 2, copy.pwrite("XY", 2))
        check("position after pwrite", 7, source.pos)
        check("pread data", "XY", copy.pread(2, 2))
        check("position after pread", 7, copy.pos)
        check("sequential read", "7", copy.sysread(1))
        check("dup advances source", 8, source.pos)
      ensure
        copy.close
      end
      File.open(File::NULL, "r+b") do |io|
        fd = io.fileno
        check_fd(io, minimum)
        io.reopen(source)
        check("reopen keeps fd", fd, io.fileno)
        check("reopen reads source", "8", io.sysread(1))
        check("reopen shares position", 9, source.pos)
        io.close_on_exec = false
        check("clear close-on-exec", false, io.close_on_exec?)
        io.close_on_exec = true
        check("set close-on-exec", true, io.close_on_exec?)
        puts "lowio minimum_fd=#{minimum} source_fd=#{source.fileno} reopened_fd=#{fd}"
      end
      IO.pipe(binmode: true) do |reader, writer|
        check_fd(reader, minimum)
        check_fd(writer, minimum)
        writer.syswrite("a\r\n\x1a")
        writer.close
        check("pipe preserves bytes", "a\r\n\x1a", reader.read)
      end
      Socket.pair(windows ? :INET : :UNIX, :STREAM, 0) do |left, right|
        check_fd(left, minimum)
        check_fd(right, minimum)
        check("send byte", 1, left.write("x"))
        check("socket readable", [right], IO.select([right], nil, nil, 5)&.first)
        check("receive byte", "x", right.read_nonblock(1))
      end
    end
  end

  fillers << File.open(File::NULL, "rb") # Occupy the source fd just closed.
  File.binwrite(path, "a\r\nb\r\nc\r\n")
  File.open(path, "r") do |io|
    check_fd(io, 128)
    check("text newline", windows ? "a\n" : "a\r\n", io.gets)
    check("text position", 3, io.pos)
    check("binary after read-ahead", "b\r\nc\r\n", io.binmode.read)
  end

  IO.pipe(binmode: true) do |reader, writer|
    check_fd(writer, 128)
    code = 'STDOUT.binmode.write("child:" + RUBY_DESCRIPTION)'
    check("child exit", true, system(ruby, "--disable-gems", "-e", code, out: writer))
    writer.close
    check("child stdout", "child:" + RUBY_DESCRIPTION, reader.read)
  end
ensure
  fillers.reverse_each(&:close)
  File.delete(path) if created
end
puts "lowio smoke ok: #{@checks} checks, fd blocks 0/1/2, #{RUBY_DESCRIPTION}"
