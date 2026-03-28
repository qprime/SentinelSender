import click


@click.group()
def main():
    pass


@main.command()
@click.argument("gcode_file", type=click.Path(exists=True))
@click.option("--port", default=None, help="Serial port (e.g. /dev/ttyUSB0)")
@click.option("--baud", default=115200, help="Baud rate")
@click.option("--machine", default=None, help="Machine profile ID")
def run(gcode_file, port, baud, machine):
    click.echo(f"Would stream: {gcode_file}")


@main.command()
def pause():
    click.echo("Pause not yet implemented")


@main.command()
def resume():
    click.echo("Resume not yet implemented")


@main.command()
def checkpoints():
    click.echo("Checkpoints not yet implemented")


@main.command()
@click.argument("checkpoint_id")
@click.option("--rewind", default=0, help="Lines to rewind before checkpoint")
def recover(checkpoint_id, rewind):
    click.echo(f"Recovery not yet implemented: {checkpoint_id}")


@main.command()
def status():
    click.echo("Status not yet implemented")


if __name__ == "__main__":
    main()
