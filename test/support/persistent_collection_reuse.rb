# Actual runtime copy counters for the maintained N/2N accumulator fixture.
module PersistentCollectionReuse
  module_function

  def check!(scaling)
    raise 'no persistent collection scaling samples' if scaling.empty?
    scaling.each do |mode, samples|
      raise 'missing N/2N persistent collection samples' unless samples.map(&:first) == [64, 128]
      small, large = samples
      if mode.end_with?('-0')
        # The original borrowed input can require one COW copy. Repeated loop
        # updates must transfer that successor instead of copying it again.
        raise "persistent receiver still copied per iteration: #{mode} #{samples.inspect}" unless small[1] <= 2 && large[1] <= 2
        raise "persistent receiver copied bytes grow superlinearly: #{mode}" unless large[2] <= 2 * small[2]
      else
        raise "forced-shared COW control inactive: #{mode}" unless small[1] >= 64 && large[1] >= 128 && large[2] > 3 * small[2]
      end
    end
    true
  end
end
