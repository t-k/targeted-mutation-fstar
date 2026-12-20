module MaxStrideDemo

let largest_stride (wide narrow:nat) : nat = if wide >= narrow then wide else narrow

let larger_than_both (wide narrow:nat)
  : Lemma (largest_stride wide narrow >= wide /\ largest_stride wide narrow >= narrow) = ()
