Import("env")

env.Append(
    LINKFLAGS=[
        "-march=rv32imc_zicsr_zifencei",
        "-mabi=ilp32",
    ]
)
