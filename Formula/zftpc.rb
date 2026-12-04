require "json"

class Zftpc < Formula
  desc "Verified FTP/FTPMC client with JSON results and persistent batches"
  homepage "https://github.com/johnneerdael/zftpd-fast"
  version "0.1.2"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.2/zftpc-0.1.2-aarch64-apple-darwin.tar.gz"
      sha256 "fd0ee6761072192997286c2fa6ef696d9ee207c360ea2a7023d90aaee38b8b12"
    end
    on_intel do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.2/zftpc-0.1.2-x86_64-apple-darwin.tar.gz"
      sha256 "bfe6ab59e545d08876ad289c41f49efa04826df7daa2d6b6396f7fe2b49041b5"
    end
  end

  on_linux do
    on_arm do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.2/zftpc-0.1.2-aarch64-unknown-linux-musl.tar.gz"
      sha256 "7f1886e5dda8213ceb35cc8751537dffb6da877b14141ac8a9da8a215642557b"
    end
    on_intel do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.2/zftpc-0.1.2-x86_64-unknown-linux-musl.tar.gz"
      sha256 "59042061c884a81df8a1577b47373182a850c9235e4ff246a3e20cf0e78eeb07"
    end
  end

  def install
    bin.install "zftpc"
  end

  test do
    assert_equal true, JSON.parse(shell_output("#{bin}/zftpc --help"))["ok"]
  end
end
