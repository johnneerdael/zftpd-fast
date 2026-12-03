require "json"

class Zftpc < Formula
  desc "Verified FTP/FTPMC client with JSON results and persistent batches"
  homepage "https://github.com/johnneerdael/zftpd-fast"
  version "0.1.1"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.1/zftpc-0.1.1-aarch64-apple-darwin.tar.gz"
      sha256 "3712d9460a8b2beb22315e9ec2e52b7d32d72415d55adad678538f57b7835130"
    end
    on_intel do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.1/zftpc-0.1.1-x86_64-apple-darwin.tar.gz"
      sha256 "6a45f60321e168fa0a42027bb23c407a5567d2264486434cba706a0b7e9e79d7"
    end
  end

  on_linux do
    on_arm do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.1/zftpc-0.1.1-aarch64-unknown-linux-musl.tar.gz"
      sha256 "5d7efec489444a8db5a8f274b0cbcc3ad62946de8191b1197bda1f90102befef"
    end
    on_intel do
      url "https://github.com/johnneerdael/zftpd-fast/releases/download/zftpc-v0.1.1/zftpc-0.1.1-x86_64-unknown-linux-musl.tar.gz"
      sha256 "18bcba628b397eb7eba67e178e0c06b09ecfb6ffa38cc4a5e8628c40f7cd57e1"
    end
  end

  def install
    bin.install "zftpc"
  end

  test do
    assert_equal true, JSON.parse(shell_output("#{bin}/zftpc --help"))["ok"]
  end
end
