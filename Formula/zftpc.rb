require "json"

class Zftpc < Formula
  desc "Verified FTP/FTPMC client with JSON results and persistent batches"
  homepage "https://github.com/johnneerdael/zftpd-fast"
  version "0.1.0"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.0/zftpc-0.1.0-aarch64-apple-darwin.tar.gz"
      sha256 "1e184ac96b0b7d99999f2372144ce48339d8fe4fbd23fb3e82ba96a982f7bb5a"
    end
    on_intel do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.0/zftpc-0.1.0-x86_64-apple-darwin.tar.gz"
      sha256 "f935d8a3fccbf4954c03e59773fe6d92532a7dfcd04d573788b22a99fc21799d"
    end
  end

  on_linux do
    on_arm do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.0/zftpc-0.1.0-aarch64-unknown-linux-musl.tar.gz"
      sha256 "6f209f97b32d4a14b33507624bae9b4f58e13dcdfe9ec117d1fafb89be252865"
    end
    on_intel do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.0/zftpc-0.1.0-x86_64-unknown-linux-musl.tar.gz"
      sha256 "b4ad997f1881f3269dd0d6c3c191cb8e60241f6c25eb4ad024aaecb2bd54c5dd"
    end
  end

  def install
    bin.install "zftpc"
  end

  test do
    assert_equal true, JSON.parse(shell_output("#{bin}/zftpc --help"))["ok"]
  end
end
