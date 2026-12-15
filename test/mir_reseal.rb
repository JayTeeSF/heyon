#!/usr/bin/env ruby
# frozen_string_literal: true
# A gate that edits a MIR artifact to withdraw or corrupt one fact must give the edited text a fresh
# ownership integrity digest, or every consumer refuses it for the digest alone and the gate learns
# nothing about the fact it withdrew. Resealing is not ownership reanalysis: the verifier still
# recomputes every ownership fact. Same rule as HeyMir.reseal_ownership_integrity_text.
# Usage: ruby test/mir_reseal.rb IN.mir OUT.mir   (or require it and call MirReseal.text)
require 'digest'

module MirReseal
  MARK = 'ownership-sha256 '

  def self.text(content)
    lines = content.split("\n", -1)
    digests = lines.count { |line| line.strip.start_with?(MARK) }
    raise 'multiple MIR ownership digests' if digests > 1
    return content if digests.zero?

    digest = Digest::SHA256.hexdigest(lines.reject { |line| line.strip.start_with?(MARK) }.join("\n"))
    lines.map { |line| line.strip.start_with?(MARK) ? MARK + digest : line }.join("\n")
  end
end

if $PROGRAM_NAME == __FILE__
  abort 'usage: ruby test/mir_reseal.rb IN.mir OUT.mir' unless ARGV.length == 2
  File.write(ARGV[1], MirReseal.text(File.read(ARGV[0])))
end
