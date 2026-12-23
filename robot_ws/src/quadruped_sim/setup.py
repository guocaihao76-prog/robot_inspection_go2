import os
from glob import glob

from setuptools import setup

package_name = 'quadruped_sim'

setup(
    name=package_name,
    version='0.1.0',
    packages=[package_name],
    data_files=[
        ('share/ament_index/resource_index/packages', ['resource/' + package_name]),
        ('share/' + package_name, ['package.xml']),
        (os.path.join('share', package_name, 'urdf'), glob('urdf/*.xacro')),
        (os.path.join('share', package_name, 'launch'), glob('launch/*.py')),
        (os.path.join('share', package_name, 'worlds'), glob('worlds/*.sdf')),
        (os.path.join('share', package_name, 'textures'), glob('textures/*.png')),
        (os.path.join('share', package_name, 'media/materials/scripts'), glob('media/materials/scripts/*.material')),
        (os.path.join('share', package_name, 'media/materials/textures'), glob('media/materials/textures/*.png')),
        (os.path.join('share', package_name, 'config'), glob('config/*.yaml')),
        (os.path.join('share', package_name, 'rviz'), glob('rviz/*.rviz')),
        (os.path.join('share', package_name, 'maps'),
         ['maps/factory_map.yaml', 'maps/factory_map.pgm']),
    ],
    install_requires=['setuptools'],
    zip_safe=True,
    maintainer='chen',
    maintainer_email='chen@todo.todo',
    description='Quadruped robot xacro model, Gazebo (gz-sim) simulation and keyboard control',
    license='Apache-2.0',
    entry_points={
        'console_scripts': [
            'trajectory_relay = quadruped_sim.trajectory_relay:main',
            'odom_tf_relay = quadruped_sim.odom_tf_relay:main',
            'cmd_vel_filter = quadruped_sim.cmd_vel_filter:main',
        ],
    },
)
